// SPDX-License-Identifier: GPL-3.0-or-later

#include "impl/FlexWorld.h"
#include "system/LowLevelSystem.h"

#ifdef HPL_USE_FLEX

#include "impl/FlexGeometryNewton.h"
#include "impl/FlexMesh.h"
#include "math/Math.h"
#include "math/Quaternion.h"
#include "physics/CharacterBody.h"
#include "physics/PhysicsBody.h"
#include "physics/PhysicsWorld.h"
#include "FlexRuntime.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <unordered_map>

namespace hpl {
namespace flex {

	struct cFloat3 { float x, y, z; };
	struct cFloat4 { float x, y, z, w; };

	struct cPose
	{
		cFloat4 position = {}, rotation = {};

		cPose() = default;
		explicit cPose(const cMatrixf& matrix)
		{
			const cVector3f p = matrix.GetTranslation();
			cQuaternion q(matrix);
			q.Normalize();
			position = {p.x, p.y, p.z, 0};
			rotation = {q.v.x, q.v.y, q.v.z, q.w};
		}
	};

	struct cShape
	{
		NvFlexCollisionGeometry geometry = {};
		NvFlexCollisionShapeType type;
		cMatrixf offset;
		cPose previous, current;
	};

	struct cBody
	{
		std::vector<cShape> shapes;
		cMatrixf transform;
		bool initialized = false;
		bool dynamic = false;
		bool movedLastTick = false;
	};

	// Each solid occupies one range of unique particles. A rigid uses one
	// shape constraint, while a soft body shares particles across clusters.
	struct cSoft
	{
		std::vector<cVector3f> centers;
		std::vector<std::vector<int>> clusters;
		std::vector<cMatrixf> poses;
		std::vector<int> nearest;
		int root = 0;
		int grip = -1;

		void Reset(const cMatrixf& transform)
		{
			poses.assign(centers.size(), transform);
			for(size_t i = 0; i < centers.size(); ++i)
				poses[i].SetTranslation(cMath::MatrixMul(transform, centers[i]));
		}
	};

	struct cRigid
	{
		int first;
		float stiffness, invMass;
		cVector3f center;
		cMatrixf transform;
		cMatrixf inertia = cMatrixf::Zero;
		cVector3f linear, angular;
		std::vector<cFloat3> rest;
		std::unique_ptr<cSoft> soft;

		cMatrixf MotionFrame() const
		{
			if(soft && soft->grip >= 0) return soft->poses[soft->grip];
			cMatrixf frame = transform;
			frame.SetTranslation(cMath::MatrixMul(transform, center));
			return frame;
		}

		cVector3f RestPoint(int i) const
		{
			const auto& p = rest[i];
			return center + cVector3f(p.x, p.y, p.z);
		}
	};

	static bool Finite(const cVector3f& v)
	{
		return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
	}

	static bool CollidesWithFluid(iPhysicsBody* body, bool playerCollision)
	{
		return body->IsActive() && body->GetCollide() && body->GetCollideFlags() &&
			(playerCollision || !body->GetCharacterBody() || !body->GetCharacterBody()->IsFlexPlayer());
	}

	// Test the short path from the held water to a prospective new sample.
	// The camera target alone could be on the other side of a thin wall.
	struct cGatherRay : iPhysicsRayCallback
	{
		explicit cGatherRay(bool playerCollision) : playerCollision(playerCollision) {}
		bool BeforeIntersect(iPhysicsBody* body) override { return CollidesWithFluid(body, playerCollision); }
		bool OnIntersect(iPhysicsBody*, cPhysicsRayParams*) override { blocked = true; return false; }
		bool playerCollision;
		bool blocked = false;
	};

	// Intersect the whole step with the oriented box. A point test alone
	// lets fast particles pass straight through a thin drain.
	struct cDrain
	{
		cMatrixf inverse;
		cVector3f half;

		bool operator==(const cDrain& other) const
		{
			return inverse == other.inverse && half == other.half;
		}

		bool Intersects(const cVector3f& start, const cVector3f& end) const
		{
			const cVector3f a = cMath::MatrixMul(inverse, start);
			const cVector3f b = cMath::MatrixMul(inverse, end);
			float enter = 0, exit = 1;
			for(int i = 0; i < 3; ++i)
			{
				const float lo = (std::min)(a.v[i], b.v[i]);
				const float hi = (std::max)(a.v[i], b.v[i]);
				const float h = half.v[i];
				if(lo > h || hi < -h) return false;
				if(lo >= -h && hi <= h) continue;
				const float delta = b.v[i] - a.v[i];
				float t0 = (-h - a.v[i]) / delta, t1 = (h - a.v[i]) / delta;
				if(t0 > t1) std::swap(t0, t1);
				enter = (std::max)(enter, t0);
				exit = (std::min)(exit, t1);
				if(enter > exit) return false;
			}
			return true;
		}
	};

	// FleX stores a unit direction in xyz and a world-space semi-axis length
	// in w. The shader inverts this basis, so reject degenerate samples.
	static bool ReadAxes(cFlexSurfaceParticle& particle, const cFloat4* const axes[3], int index, float radius)
	{
		cVector3f basis[3];
		for(int j = 0; j < 3; ++j)
		{
			const auto& q = axes[j][index];
			basis[j] = cVector3f(q.x, q.y, q.z);
			if(!(q.w >= 0.1f * radius && q.w <= radius) || !(std::abs(basis[j].SqrLength() - 1) < 1e-3f))
				return false;
			for(int k = 0; k < j; ++k)
				if(std::abs(cMath::Vector3Dot(basis[j], basis[k])) > 1e-3f) return false;
			particle.mvAxes[j] = basis[j] * q.w;
		}
		return true;
	}

	static bool IsRigidPose(const cMatrixf& pose)
	{
		// A saved pose must still be a proper rotation and translation.
		// Any asset scale was already applied when sampling local positions.
		for(float x : pose.v) if(!std::isfinite(x)) return false;
		cQuaternion q(pose);
		q.Normalize();
		cMatrixf rotation = cMatrixf::Identity;
		q.ToRotationMatrix(rotation);
		rotation.SetTranslation(pose.GetTranslation());
		for(int i = 0; i < 16; ++i)
			if(!(std::abs(rotation.v[i] - pose.v[i]) < 1e-4f)) return false;
		return true;
	}

	// FleX consumes parallel arrays for both shapes and rigid constraints.
	template<class T> struct cUploadArray
	{
		std::vector<T> data;
		cBuffer<T> buffer;

		bool Upload(cRuntime& api)
		{
			if(!data.empty() && !buffer.Write(api, data)) return false;
			data.clear();
			return true;
		}
	};

	class cWorldSolver final : public iFlexWorld
	{
	public:
		cWorldSolver(const std::shared_ptr<cRuntime>& runtime, int maxParticles)
			: mpApi(runtime), mlMaxParticles(maxParticles) {}

		~cWorldSolver() override
		{
			if(mpSolver) mpApi->DestroySolver(mpSolver);
			while(!mBodies.empty()) ForgetBody(mBodies.begin()->first);
			ReleaseMeshes();
		}

		bool Init(const cFlexSettings& settings)
		{
			NvFlexSolverDesc desc;
			mpApi->SetSolverDescDefaults(&desc);
			desc.maxParticles = mlMaxParticles;
			// FleX fixes both pool sizes at creation. Reserve the diffuse pool
			// independently so enabling spray never resamples the world.
			desc.maxDiffuseParticles = 0;
			if(mpApi->GetDiffuseParticles && mpApi->SetDiffuseParticles)
				desc.maxDiffuseParticles = cFlexSettings::RoundDiffuseCapacity(settings.mlMaxDiffuseParticles);
			desc.maxNeighborsPerParticle = cFlexSettings::MaxNeighborsPerParticle;
			mpSolver = mpApi->CreateSolver(mpApi->mpLibrary, &desc);
			if(!mpSolver && desc.maxDiffuseParticles && !cRuntime::Failed())
			{
				Warning("FleX could not allocate the diffuse pool. Retrying without spray and foam.\n");
				desc.maxDiffuseParticles = 0;
				mpSolver = mpApi->CreateSolver(mpApi->mpLibrary, &desc);
			}
			mlDiffuseCapacity = desc.maxDiffuseParticles;
			if(!mpSolver || !mReadback.Reserve(*mpApi, mlMaxParticles)) return false;

			// In metres. Leave numPlanes zero: even the floor comes from Newton.
			// At exactly equal radii FleX 1.2 can produce NaNs on regular
			// fluid grids. Leave a tiny margin in the neighbor search only,
			// preserving the spacing used by the editor and rigid samples.
			mParams.radius = (std::max)(settings.mfRadius, settings.GetSpacing() / 0.9999f);
			mParams.fluidRestDistance = mParams.solidRestDistance = settings.GetSpacing();
			mParams.collisionDistance = settings.GetCollisionDistance();
			mParams.shapeCollisionMargin = 0.5f * mParams.collisionDistance;
			mParams.maxSpeed = cFlexArea::MaxSpeed;
			mParams.maxAcceleration = 100;
			mParams.buoyancy = 1;
			mParams.solidPressure = 1;
			// Fractions of the solver radius. Keep thin sheets connected and
			// limit the screen footprint of particles with distant neighbors.
			mParams.anisotropyMin = 0.35f;
			mParams.anisotropyMax = 0.90f;
			mParams.relaxationMode = eNvFlexRelaxationLocal;
			mParams.relaxationFactor = 1;
			return true;
		}

		bool Emit(const cVector3f& center, const cVector3f& velocity, int side) override
		{
			const int first = static_cast<int>(mvParticles.size());
			const int available = mlMaxParticles - first - mlRigidParticles;
			if(side <= 0 || side > available / side / side)
			{
				Warning("FleX capacity reached (%d particles, %d available).\n", mlMaxParticles, available);
				return false;
			}
			const int count = side * side * side;

			const float spacing = mParams.fluidRestDistance;
			const float invMass = FluidInvMass();
			const cVector3f origin = center - cVector3f(0.5f * (side - 1) * spacing);
			std::vector<cFloat4> positions;
			positions.reserve(count);
			for(int z = 0; z < side; ++z)
			for(int y = 0; y < side; ++y)
			for(int x = 0; x < side; ++x)
			{
				const cVector3f p = origin + cVector3f(float(x), float(y), float(z)) * spacing;
				positions.push_back({p.x, p.y, p.z, invMass});
			}
			const cFloat3 v = {velocity.x, velocity.y, velocity.z};
			if(!Spawn(first, positions, v)) return false;
			for(const auto& p : positions) mvParticles.emplace_back(p.x, p.y, p.z);
			Log("FleX: emitted %d particles (%d active).\n", count, first + count + mlRigidParticles);
			return true;
		}

		bool QueueStream(const cMatrixf& nozzle, float speed) override
		{
			if(!IsRigidPose(nozzle)) return false;
			// Put the positive Z face of a transient inflow at the nozzle.
			const float spacing = mParams.fluidRestDistance;
			auto& area = mStream.area;
			area.mBehavior = eFlexFlowBehavior_Inflow;
			area.mvSize = cVector3f(iPhysicsWorld::FlexStreamWidth * spacing);
			area.mtxTransform = nozzle;
			area.mtxTransform.SetTranslation(cMath::MatrixMul(nozzle, cVector3f(0, 0, -0.5f * area.mvSize.z)));
			area.mfInitialVelocity = speed;
			return true;
		}

		bool BeginFluidGrab(const cVector3f& origin, const cVector3f& direction, float& distance) override
		{
			if(!mvHeldFluid.empty() || mlHeldRigid || !Finite(origin) || !std::isfinite(distance) ||
				!(distance > 0 && std::abs(direction.SqrLength() - 1) < 1e-3f)) return false;
			const auto& particles = GetParticles();
			if(mlPending) return false;
			const float spacing = mParams.fluidRestDistance;
			const float hitRadius = (std::max)(0.04f, 0.85f * spacing);
			float depth = distance;
			int seed = -1;
			for(int i = 0; i < static_cast<int>(particles.size()); ++i)
			{
				const auto delta = particles[i] - origin;
				const float t = cMath::Vector3Dot(delta, direction);
				if(t > 0 && t < depth && (delta - direction * t).SqrLength() <= hitRadius * hitRadius)
				{
					depth = t;
					seed = i;
				}
			}
			if(seed < 0) return false;
			if(mvBallSites.empty()) BuildBallSites(spacing);
			if(!mHeldVelocity.Reserve(*mpApi, static_cast<int>(mvBallSites.size()))) return false;
			mvHeldFluid.push_back({seed, 0});
			mfGatherCredit = 0;
			mlGatherStart = 0;
			mvHoldTarget = origin + direction * depth;
			distance = depth;
			return true;
		}

		bool MoveFluidGrab(const cVector3f& target) override
		{
			if(mvHeldFluid.empty() || !Finite(target)) return false;
			mvHoldTarget = target;
			return true;
		}

		void ReleaseFluidGrab(const cVector3f& velocity) override
		{
			if(!mvHeldFluid.empty() && Finite(velocity) && velocity.SqrLength() > 0 &&
				!SetHeldVelocities(velocity, 0))
				Warning("FleX could not throw held fluid. Dropping it instead.\n");
			mvHeldFluid.clear();
		}

		void ClearFluid() override
		{
			mStream = {};
			mvHeldFluid.clear();
			mlPending = mlSurfacePending = 0;
			mvParticles.clear();
			mvPrevious.clear();
			mvSurface.clear();
			ClearDiffuse();
		}

		void ClearDiffuse() override
		{
			// Forget unread results too. A warm solver may survive F7, a live
			// toggle or a drain and receive a fresh inflow on the very next step.
			if(mbDiffuseActive && !cRuntime::Failed())
				mpApi->SetDiffuseParticles(mpSolver, mDiffusePositions.Get(), mDiffuseVelocities.Get(), 0);
			mbDiffuseActive = mbDiffusePending = false;
			mlActiveDiffuse = 0;
			mvDiffuse.clear();
		}

		int AddRigid(const std::vector<cVector3f>& samples, const cMatrixf& transform,
					 float mass, float stiffness) override
		{
			if(samples.size() < 4 || samples.size() > mlMaxParticles - mlRigidParticles - mvParticles.size()
				|| !std::isfinite(mass) || mass <= 0 || !(stiffness > 0 && stiffness <= 1)
				|| mlNextHandle == (std::numeric_limits<int>::max)()) return 0;
			const int count = static_cast<int>(samples.size());
			cRigid rigid;
			rigid.invMass = count / mass;
			if(!std::isfinite(rigid.invMass)) return 0;
			rigid.first = mlMaxParticles - mlRigidParticles - count;
			rigid.stiffness = stiffness;
			rigid.center = cVector3f(0);
			for(const auto& v : samples) rigid.center += v;
			rigid.center = rigid.center / float(count);
			if(!Finite(rigid.center)) return 0;

			rigid.rest.reserve(count);
			// Equal-mass point samples. Compute the body-frame tensor once, including
			// products of inertia for meshes whose axes are not principal axes.
			rigid.inertia.m[3][3] = 1;
			const float particleMass = mass / count;
			for(const auto& v : samples)
			{
				const cVector3f local = v - rigid.center;
				rigid.rest.push_back({local.x, local.y, local.z});
				const float length2 = local.SqrLength();
				for(int i = 0; i < 3; ++i)
				for(int j = 0; j < 3; ++j)
					rigid.inertia.m[i][j] += particleMass * ((i == j ? length2 : 0) - local.v[i]*local.v[j]);
			}
			for(float value : rigid.inertia.v) if(!std::isfinite(value)) return 0;

			// Reserve compaction scratch before accepting a second rigid, so
			// removing any body later never needs to allocate or stall for a map.
			if(!mRigids.empty() && (!mMovePositions.Reserve(*mpApi, mlMaxParticles)
				|| !mMoveVelocities.Reserve(*mpApi, mlMaxParticles))) return 0;
			if(!PlaceRigid(rigid, transform)) return 0;
			const int handle = mlNextHandle++;
			mRigids.emplace(handle, std::move(rigid));
			mlRigidParticles += count;
			return handle;
		}

		int AddSoft(const cFlexSoftMesh& mesh, const cMatrixf& transform, float mass, float stiffness) override
		{
			if(mesh.clusters.size() < 2 || mesh.clusters.size() != mesh.centers.size() ||
				mesh.particles.size() > mlMaxParticles - ActiveParticleCount()) return 0;
			auto soft = std::make_unique<cSoft>();
			soft->nearest.assign(mesh.particles.size(), -1);
			// Remember one nearby frame per sample for inlet occupancy tests.
			for(int i = 0; i < static_cast<int>(mesh.clusters.size()); ++i)
			{
				if(mesh.clusters[i].size() < 4 || mesh.clusters[i].size() > mesh.particles.size() ||
					!Finite(mesh.centers[i])) return 0;
				int previous = -1;
				for(int j : mesh.clusters[i])
				{
					if(j <= previous || j >= static_cast<int>(mesh.particles.size())) return 0;
					previous = j;
					int& closest = soft->nearest[j];
					const auto& p = mesh.particles[j];
					if(closest < 0 || (p - mesh.centers[i]).SqrLength() < (p - mesh.centers[closest]).SqrLength())
						closest = i;
				}
			}
			if(std::find(soft->nearest.begin(), soft->nearest.end(), -1) != soft->nearest.end()) return 0;
			const int handle = AddRigid(mesh.particles, transform, mass, stiffness);
			if(!handle) return 0;
			auto& body = mRigids.at(handle);
			soft->centers = mesh.centers;
			soft->clusters = mesh.clusters;
			// Keep the mesh pivot and save pose tied to a central cluster, even
			// when the player grips a limb. Skinning uses all the solved frames.
			for(int i = 1; i < static_cast<int>(soft->centers.size()); ++i)
				if((soft->centers[i] - body.center).SqrLength() < (soft->centers[soft->root] - body.center).SqrLength())
					soft->root = i;
			soft->Reset(transform);
			body.soft = std::move(soft);
			return handle;
		}

		const std::vector<cMatrixf>* GetClusterPoses(int handle) const override
		{
			auto it = mRigids.find(handle);
			return it != mRigids.end() && it->second.soft ? &it->second.soft->poses : nullptr;
		}

		bool ResetRigid(int handle, const cMatrixf& transform) override
		{
			auto it = mRigids.find(handle);
			if(it == mRigids.end() || !PlaceRigid(it->second, transform)) return false;
			if(mlHeldRigid == handle) SetHeldRigid(0, nullptr);
			return true;
		}

		bool GetRigidTransform(int handle, cMatrixf& transform) override
		{
			auto it = mRigids.find(handle);
			if(it == mRigids.end()) return false;
			transform = it->second.transform;
			return true;
		}

		bool GetRigidMotion(int handle, cFlexRigidMotion& motion) override
		{
			auto it = mRigids.find(handle);
			if(it == mRigids.end()) return false;
			const cRigid& rigid = it->second;
			motion.mtxTransform = rigid.MotionFrame();
			const cMatrixf rotation = motion.mtxTransform.GetRotation();
			motion.mfMass = static_cast<float>(rigid.rest.size()) / rigid.invMass;
			motion.mvLinearVelocity = rigid.linear;
			motion.mvAngularVelocity = rigid.angular;
			motion.mtxInertia = cMath::MatrixMul(cMath::MatrixMul(rotation, rigid.inertia), rotation.GetTranspose());
			return true;
		}

		bool SetRigidVelocity(int handle, const cVector3f& linear, const cVector3f& angular) override
		{
			auto it = mRigids.find(handle);
			if(it == mRigids.end() || !Finite(linear) || !Finite(angular)) return false;
			cRigid& rigid = it->second;
			const auto* soft = rigid.soft.get();
			const auto* grip = soft && soft->grip >= 0 ? &soft->clusters[soft->grip] : nullptr;
			const int count = static_cast<int>(grip ? grip->size() : rigid.rest.size());
			if(!mVelocity.Reserve(*mpApi, count)) return false;
			cFloat3* velocities = mVelocity.Map();
			if(!velocities) return false;
			// Each point follows v + omega x r. Leave positions and constraints
			// to the solver so contact with geometry, fluid and other rigids persists.
			for(int i = 0; i < count; ++i)
			{
				const auto& p = rigid.rest[i];
				const auto r = grip ? cMath::MatrixMul3x3(soft->poses[soft->grip],
					rigid.RestPoint((*grip)[i]) - soft->centers[soft->grip])
					: cMath::MatrixMul3x3(rigid.transform, cVector3f(p.x, p.y, p.z));
				const auto v = linear + cMath::Vector3Cross(angular, r);
				if(!Finite(v))
				{
					mVelocity.Unmap();
					return false;
				}
				velocities[i] = {v.x, v.y, v.z};
			}
			mVelocity.Unmap();
			// Only the picked cluster follows the controller. The rest of the
			// mesh can bend under gravity or collide with the world while held.
			for(int i = 0; i < count; )
			{
				int run = grip ? 1 : count;
				while(grip && i + run < count && (*grip)[i + run] == (*grip)[i] + run) ++run;
				const NvFlexCopyDesc range = {i, rigid.first + (grip ? (*grip)[i] : 0), run};
				mpApi->SetVelocities(mpSolver, mVelocity.Get(), &range);
				i += run;
			}
			rigid.linear = linear;
			rigid.angular = angular;
			return true;
		}

		bool SetHeldRigid(int handle, iCharacterBody* player, const cVector3f* hit = nullptr) override
		{
			if((handle && !mvHeldFluid.empty()) || (hit && !Finite(*hit))) return false;
			if(handle ? (!player || mRigids.find(handle) == mRigids.end()) : player != nullptr) return false;
			if(mlHeldRigid == handle && mpHolder == player) return true;
			if(mlHeldRigid)
			{
				auto& held = mRigids.at(mlHeldRigid);
				if(held.soft) held.soft->grip = -1;
			}
			if(handle && mRigids.at(handle).soft)
			{
				auto& soft = *mRigids.at(handle).soft;
				soft.grip = soft.root;
				if(hit)
					for(int i = 0; i < static_cast<int>(soft.poses.size()); ++i)
						if((soft.poses[i].GetTranslation() - *hit).SqrLength() <
							(soft.poses[soft.grip].GetTranslation() - *hit).SqrLength()) soft.grip = i;
			}
			mlHeldRigid = handle;
			mpHolder = player;
			mbRigidsDirty = mbDirty = true;
			return true;
		}

		bool HasRigids() const override { return !mRigids.empty(); }

		void RemoveRigid(int handle) override
		{
			auto it = mRigids.find(handle);
			if(it == mRigids.end()) return;
			if(mlHeldRigid == handle) SetHeldRigid(0, nullptr);
			const int first = mlMaxParticles - mlRigidParticles;
			const int hole = it->second.first;
			const int count = static_cast<int>(it->second.rest.size());
			if(first < hole)
			{
				// Rigid particles occupy a packed suffix. Move surviving particles
				// up over the hole on the GPU, preserving positions AND velocities.
				MoveParticles(first, first + count, hole - first);
				for(auto& entry : mRigids)
					if(entry.second.first < hole) entry.second.first += count;
			}
			mRigids.erase(it);
			mlRigidParticles -= count;
			mbRigidsDirty = true;
		}

		bool Update(iPhysicsWorld& world, float dt, cFlexFlows* flows) override
		{
			if(cRuntime::Failed()) return false;
			const auto& settings = world.GetFlexSettings();
			dt *= settings.mfTimeScale;
			// Newton keeps moving during a FleX pause. Do not integrate a zero step
			// or infer velocities from all the motion that occurred while paused.
			if(dt <= 0)
			{
				mStream = {};
				mvHeldFluid.clear();
				mbWasPaused = true;
				return true;
			}
			if((flows || !mvDrains.empty()) && !DrainFluid(flows)) return false;
			if(!mvHeldFluid.empty())
			{
				GetParticles();
				if(!mlPending) GatherFluid(world, dt);
				// Counter gravity and close the gap over about 50 ms of simulated
				// time. Limit each correction to 80% of the remaining distance.
				if(mlPending || !SetHeldVelocities(world.GetFlexGravity() * -dt, (std::min)(20.0f, 0.8f / dt)))
					mvHeldFluid.clear();
			}
			if(!UpdateFlows(flows, dt)) return false;
			if(mvDrains.empty()) mvPrevious.clear();
			else mvPrevious = mvParticles;

			if(mvParticles.empty() && !HasRigids())
			{
				// Newton can keep moving while a drained solver waits for a new source.
				mbWasPaused = true;
				return true;
			}
			if(mbRigidsDirty && !SyncRigids()) return false;
			if(!SyncBodies(world)) return false;
			mpApi->SetActiveCount(mpSolver, ActiveParticleCount());
			mbWasPaused = false;
			const cVector3f gravity = world.GetFlexGravity();
			for(int i = 0; i < 3; ++i) mParams.gravity[i] = gravity.v[i];
			mParams.numIterations = settings.mlIterations;
			mParams.staticFriction = settings.mfStaticFriction;
			mParams.dynamicFriction = settings.mfDynamicFriction;
			mParams.particleFriction = settings.GetParticleFriction();
			mParams.adhesion = settings.mfAdhesion;
			mParams.cohesion = settings.mfCohesion;
			mParams.viscosity = settings.mfViscosity;
			mParams.surfaceTension = settings.mfSurfaceTension;
			mParams.vorticityConfinement = settings.mfVorticityConfinement;
			PrepareSurface(settings);
			PrepareDiffuse(settings);
			mpApi->SetParams(mpSolver, &mParams);
			mpApi->UpdateSolver(mpSolver, dt, settings.mlSubsteps, false);

			// Queue fluid readback for the next frame or area operation.
			if(HasRigids())
				mpApi->GetRigids(mpSolver, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
					mRigidRotations.buffer.Get(), mRigidTranslations.buffer.Get());
			mlPending = static_cast<int>(mvParticles.size());
			const NvFlexCopyDesc range = {0, 0, mlPending};
			if(mlPending) mpApi->GetParticles(mpSolver, mReadback.Get(), &range);
			// Solver indices [0, fluid count) exclude all rigid particles. Queue
			// every requested output before the same flush as the raw positions.
			mlSurfacePending = settings.mbSurfaceRendering ? mlPending : 0;
			if(mParams.smoothing > 0) mpApi->GetSmoothParticles(mpSolver, mSmooth.Get(), &range);
			if(mParams.anisotropyScale > 0)
				mpApi->GetAnisotropy(mpSolver, mAxes[0].Get(), mAxes[1].Get(), mAxes[2].Get(), &range);
			if(mbDiffuseActive)
			{
				mpApi->GetDiffuseParticles(mpSolver, mDiffusePositions.Get(), mDiffuseVelocities.Get(), mDiffuseCount.Get());
				mlActiveDiffuse = -1;
				mbDiffusePending = true;
			}
			mpApi->Flush(mpApi->mpLibrary);
			return !cRuntime::Failed() && (!HasRigids() || ReadRigidPoses(dt));
		}

		const std::vector<cVector3f>& GetParticles() override
		{
			if(mlPending)
			{
				const cFloat4* p = mReadback.Map();
				if(!p)
				{
					Warning("FleX particle readback failed.\n");
					return mvParticles;
				}
				for(int i = 0; i < mlPending; ++i)
					mvParticles[i] = cVector3f(p[i].x, p[i].y, p[i].z);
				mReadback.Unmap();
				mlPending = 0;
			}
			return mvParticles;
		}

		const std::vector<cFlexSurfaceParticle>& GetSurfaceParticles() override
		{
			if(!mlSurfacePending && mvSurface.size() == mvParticles.size()) return mvSurface;
			const auto& raw = GetParticles();
			const cFloat4* smooth = mlSurfacePending && mParams.smoothing > 0 ? mSmooth.Map() : nullptr;
			const cFloat4* axes[3] = {};
			if(mlSurfacePending && mParams.anisotropyScale > 0)
				for(int j = 0; j < 3; ++j) axes[j] = mAxes[j].Map();
			const bool haveAxes = axes[0] && axes[1] && axes[2];

			// Particles emitted since the last solver update have only raw
			// positions. Also use spheres when native anisotropy is unavailable.
			const float r = 0.85f * mParams.fluidRestDistance;
			const int first = mlSurfacePending ? 0 : static_cast<int>(mvSurface.size());
			mvSurface.resize(raw.size());
			for(int i = first; i < static_cast<int>(raw.size()); ++i)
			{
				auto& particle = mvSurface[i];
				particle.mvPosition = raw[i];
				if(smooth && i < mlSurfacePending)
				{
					const cVector3f position(smooth[i].x, smooth[i].y, smooth[i].z);
					if(Finite(position)) particle.mvPosition = position;
				}
				if(!haveAxes || i >= mlSurfacePending || !ReadAxes(particle, axes, i, mParams.radius))
				{
					particle.mvAxes[0] = cVector3f(r, 0, 0);
					particle.mvAxes[1] = cVector3f(0, r, 0);
					particle.mvAxes[2] = cVector3f(0, 0, r);
				}
			}
			if(smooth) mSmooth.Unmap();
			for(int j = 0; j < 3; ++j) if(axes[j]) mAxes[j].Unmap();
			mlSurfacePending = 0;
			return mvSurface;
		}

		cFlexParticleStats GetParticleStats() override
		{
			return {ActiveParticleCount(), mlMaxParticles, ActiveDiffuseCount(), mlDiffuseCapacity};
		}

		const std::vector<cFlexDiffuseParticle>& GetDiffuseParticles() override
		{
			if(!mbDiffusePending) return mvDiffuse;
			mbDiffusePending = false;
			mvDiffuse.clear();
			const int n = ActiveDiffuseCount();
			if(!n) return mvDiffuse;

			const cFloat4* p = mDiffusePositions.Map();
			const cFloat4* v = mDiffuseVelocities.Map();
			if(p && v)
			{
				// Both FleX 1.2 backends return remaining seconds in position.w.
				// A lifetime reduction can leave older samples above the new limit.
				const float invLifetime = 1.0f / mParams.diffuseLifetime;
				for(int i = 0; i < n; ++i)
				{
					const cVector3f position(p[i].x, p[i].y, p[i].z);
					const cVector3f velocity(v[i].x, v[i].y, v[i].z);
					if(!std::isfinite(position.SqrLength()) || !std::isfinite(velocity.SqrLength()) ||
						!(p[i].w > 0) || !std::isfinite(p[i].w)) continue;
					if(Drained(mvDrains, position, position)) continue;
					mvDiffuse.push_back({position, velocity, (std::min)(1.0f, p[i].w * invLifetime)});
				}
			}
			else Warning("FleX diffuse particle readback failed.\n");
			if(p) mDiffusePositions.Unmap();
			if(v) mDiffuseVelocities.Unmap();
			return mvDiffuse;
		}

		void ForgetBody(iPhysicsBody* body) override
		{
			auto it = mBodies.find(body);
			if(it == mBodies.end()) return;
			for(const auto& s : it->second.shapes)
				if(s.type == eNvFlexShapeTriangleMesh) mvRetired.push_back(s.geometry.triMesh.mesh);
			mBodies.erase(it);
			mbDirty = true;
		}

	private:
		int ActiveParticleCount() const { return mlRigidParticles + static_cast<int>(mvParticles.size()); }

		// Share the queued count between stats and rendering. Hidden or drained
		// tracers can still occupy solver slots even if Lux draws fewer quads.
		int ActiveDiffuseCount()
		{
			if(mlActiveDiffuse >= 0) return mlActiveDiffuse;
			const int* count = mDiffuseCount.Map();
			if(count)
			{
				mlActiveDiffuse = *count;
				mDiffuseCount.Unmap();
			}
			if(mlActiveDiffuse < 0 || mlActiveDiffuse > mlDiffuseCapacity)
			{
				Warning("Invalid FleX diffuse particle count %d. Skipping this frame.\n", mlActiveDiffuse);
				mlActiveDiffuse = 0;
			}
			return mlActiveDiffuse;
		}

		// A central sample and up to three concentric layers. A layer at n
		// rest distances has roughly 4*pi*n^2 sites. Use a Fibonacci sphere
		// so the outside stays round even when viewed along a grid diagonal.
		void BuildBallSites(float spacing)
		{
			const int layers = (std::max)(1, (std::min)(3, int(0.22f / spacing)));
			mfGatherRadius = 2.5f * (std::max)(spacing, (std::min)(0.22f, 4 * spacing));
			mvBallSites.emplace_back(0.0f);
			for(int layer = 1; layer <= layers; ++layer)
			{
				const int count = 12 * layer * layer;
				const float goldenAngle = kPif * (3.0f - std::sqrt(5.0f));
				std::vector<cVector3f> shell;
				for(int i = 0; i < count; ++i)
				{
					const float y = 1.0f - (2 * i + 1) / float(count);
					const float r = std::sqrt(1 - y * y);
					const float angle = i * goldenAngle;
					shell.emplace_back(r * std::cos(angle), y, r * std::sin(angle));
				}

				// Spread partial layers over the whole surface instead of filling
				// one pole first. Compute this ordering only once per solver.
				std::vector<float> nearest(count, 5.0f);
				for(int i = 0; i < count; ++i)
				{
					const int next = int(std::max_element(nearest.begin(), nearest.end()) - nearest.begin());
					mvBallSites.push_back(shell[next] * (layer * spacing));
					for(int j = 0; j < count; ++j)
						nearest[j] = (std::min)(nearest[j], (shell[next] - shell[j]).SqrLength());
				}
			}
		}

		void GatherFluid(iPhysicsWorld& world, float dt)
		{
			const int capacity = static_cast<int>(mvBallSites.size());
			const int held = static_cast<int>(mvHeldFluid.size());
			if(held == capacity || mvParticles.size() == mvHeldFluid.size()) return;

			// Fill over roughly 0.2 simulated seconds. No burst after waiting
			// for more water. Only inspect the fluid prefix, never rigid slots.
			mfGatherCredit += dt * capacity / 0.2f;
			const int budget = (std::min)(capacity - held, int(mfGatherCredit));
			mfGatherCredit -= std::floor(mfGatherCredit);
			if(!budget) return;
			const auto seed = std::find_if(mvHeldFluid.begin(), mvHeldFluid.end(),
				[](const cHeldSample& sample) { return sample.site == 0; });
			const auto center = mvParticles[seed->index];
			mvNearby.clear();
			auto next = mvHeldFluid.begin();
			for(int i = 0; i < static_cast<int>(mvParticles.size()); ++i)
			{
				if(next != mvHeldFluid.end() && next->index == i) { ++next; continue; }
				const float d2 = (mvParticles[i] - center).SqrLength();
				if(d2 <= mfGatherRadius * mfGatherRadius) mvNearby.emplace_back(d2, i);
			}

			// Prefer nearby water. Bound ray queries per step even when a wall
			// blocks the nearest samples, resuming farther out on the next step.
			std::sort(mvNearby.begin(), mvNearby.end());
			if(mlGatherStart >= mvNearby.size()) mlGatherStart = 0;
			const size_t end = (std::min)(mvNearby.size(), mlGatherStart + 48);
			for(; mlGatherStart < end; ++mlGatherStart)
			{
				const auto& candidate = mvNearby[mlGatherStart];
				const auto& p = mvParticles[candidate.second];
				if(candidate.first > 1e-10f)
				{
					cGatherRay ray(world.GetFlexSettings().mbPlayerCollision);
					world.CastRay(&ray, center, p, false, false, false, true);
					float distance = std::sqrt(candidate.first);
					if(ray.blocked || world.PickFlexRigid(center, (p - center) / distance, distance)) continue;
				}
				// Swap destinations if that reduces total squared travel. This
				// reduces crossings as a flat puddle folds into the ball.
				int site = static_cast<int>(mvHeldFluid.size());
				for(auto& sample : mvHeldFluid)
				{
					if(!sample.site) continue;
					if(cMath::Vector3Dot(p - mvParticles[sample.index],
							mvBallSites[site] - mvBallSites[sample.site]) < 0)
						std::swap(site, sample.site);
				}
				mvHeldFluid.push_back({candidate.second, site});
				if(static_cast<int>(mvHeldFluid.size()) == held + budget) break;
			}
			if(static_cast<int>(mvHeldFluid.size()) == held) return;
			mlGatherStart = 0;
			std::sort(mvHeldFluid.begin(), mvHeldFluid.end());
		}

		// Apply a bounded velocity correction. FleX still owns positions, mass and
		// collision response. A throw uses zero gain and one common velocity.
		bool SetHeldVelocities(const cVector3f& velocity, float gain)
		{
			const int count = static_cast<int>(mvHeldFluid.size());
			cFloat3* velocities = mHeldVelocity.Map();
			if(!velocities) return false;
			// Scale all velocities together. Clamping them independently can
			// compress the ball on a fast turn and eject particles.
			const float limit2 = mParams.maxSpeed * mParams.maxSpeed;
			float maxSpeed2 = limit2;
			for(int i = 0; i < count; ++i)
			{
				const auto& sample = mvHeldFluid[i];
				const auto error = mvHoldTarget + mvBallSites[sample.site] - mvParticles[sample.index];
				const auto v = velocity + error * gain;
				maxSpeed2 = (std::max)(maxSpeed2, v.SqrLength());
				velocities[i] = {v.x, v.y, v.z};
			}
			if(maxSpeed2 > limit2)
			{
				const float scale = mParams.maxSpeed / std::sqrt(maxSpeed2);
				for(int i = 0; i < count; ++i)
				{
					auto& v = velocities[i];
					v = {v.x * scale, v.y * scale, v.z * scale};
				}
			}
			mHeldVelocity.Unmap();
			// Upload adjacent solver slots together, leaving all other velocities intact.
			for(int i = 0; i < count; )
			{
				const int first = mvHeldFluid[i].index;
				int run = 1;
				while(i + run < count && mvHeldFluid[i + run].index == first + run) ++run;
				const NvFlexCopyDesc range = {i, first, run};
				mpApi->SetVelocities(mpSolver, mHeldVelocity.Get(), &range);
				i += run;
			}
			return true;
		}

		void MoveParticles(int from, int to, int count)
		{
			const NvFlexCopyDesc read = {from, 0, count}, write = {0, to, count};
			mpApi->GetParticles(mpSolver, mMovePositions.Get(), &read);
			mpApi->GetVelocities(mpSolver, mMoveVelocities.Get(), &read);
			mpApi->SetParticles(mpSolver, mMovePositions.Get(), &write);
			mpApi->SetVelocities(mpSolver, mMoveVelocities.Get(), &write);
		}

		float FluidInvMass() const
		{
			// Match the rigid bodies' kg units at a density of 1000 kg/m^3.
			const float s = mParams.fluidRestDistance;
			return 1.0f / (1000.0f * s * s * s);
		}

		static bool Drained(const std::vector<cDrain>& drains, const cVector3f& start, const cVector3f& end)
		{
			for(const auto& drain : drains)
				if(drain.Intersects(start, end)) return true;
			return false;
		}

		bool DrainFluid(const cFlexFlows* flows)
		{
			// Readback describes the step just completed. A script may have
			// moved, enabled or removed a drain since that step began.
			mvLastDrains.swap(mvDrains);
			mvDrains.clear();
			if(flows)
			{
				for(const auto& entry : flows->areas)
				{
					const auto& area = entry.second.area;
					if(area.mBehavior == eFlexFlowBehavior_Outflow)
						mvDrains.push_back({cMath::MatrixInverse(area.mtxTransform), area.mvSize * 0.5f});
				}
			}
			if(mvDrains.empty() && mvPrevious.empty()) return true;
			const bool changed = mvLastDrains != mvDrains;
			const int count = static_cast<int>(GetParticles().size());
			if(mlPending) return false;
			mvRemoved.resize(count);
			int remaining = count;
			for(int i = 0; i < count; ++i)
			{
				const auto& p = mvParticles[i];
				const bool swept = i < static_cast<int>(mvPrevious.size());
				// New drains only see the current point. An unchanged drain
				// already tested that point as the end of the sweep.
				mvRemoved[i] = (swept && Drained(mvLastDrains, mvPrevious[i], p)) ||
					((!swept || changed) && Drained(mvDrains, p, p));
				remaining -= mvRemoved[i];
			}
			if(remaining == count) return true;

			// Forget drained samples before new inflows can reuse their slots.
			auto removed = std::remove_if(mvHeldFluid.begin(), mvHeldFluid.end(),
				[&](const cHeldSample& s) { return mvRemoved[s.index]; });
			if(removed != mvHeldFluid.end())
			{
				mvHeldFluid.erase(removed, mvHeldFluid.end());
				// Close holes from the outside in. If the seed drained, another
				// survivor takes the center before gathering can resume.
				std::vector<bool> used(mvHeldFluid.size());
				for(const auto& s : mvHeldFluid)
					if(s.site < int(used.size())) used[s.site] = true;
				int hole = 0;
				for(auto& s : mvHeldFluid)
				{
					if(s.site < int(used.size())) continue;
					while(used[hole]) ++hole;
					s.site = hole++;
				}
			}
			auto held = mvHeldFluid.begin();
			// Fill only the holes in the surviving prefix. Move contiguous
			// runs on-device so we never read velocities back or touch rigids.
			int tail = remaining;
			for(int i = 0; i < remaining; )
			{
				if(!mvRemoved[i]) { ++i; continue; }
				while(tail < count && mvRemoved[tail]) ++tail;
				if(tail == count) return false;
				int run = 1;
				while(i + run < remaining && tail + run < count && mvRemoved[i + run] && !mvRemoved[tail + run]) ++run;
				if(!mMovePositions.Reserve(*mpApi, mlMaxParticles) ||
					!mMoveVelocities.Reserve(*mpApi, mlMaxParticles)) return false;
				MoveParticles(tail, i, run);
				std::copy_n(mvParticles.begin() + tail, run, mvParticles.begin() + i);
				while(held != mvHeldFluid.end() && held->index < tail) ++held;
				while(held != mvHeldFluid.end() && held->index < tail + run)
				{
					held->index += i - tail;
					++held;
				}
				tail += run;
				i += run;
			}
			std::sort(mvHeldFluid.begin(), mvHeldFluid.end());
			mvParticles.resize(remaining);
			mvSurface.clear();
			mlSurfacePending = 0;
			if(!remaining) ClearDiffuse();
			return true;
		}

		// Mark lattice sites that would spawn on top of an existing sample.
		// Projecting into the source grid keeps this linear in particle count,
		// even for a blocked outlet covering thousands of sites.
		void MarkOccupied(const cMatrixf& inverse, const cVector3f& origin, const cVector3l& count)
		{
			const float spacing = mParams.fluidRestDistance;
			auto mark = [&](const cVector3f& p)
			{
				const auto q = (cMath::MatrixMul(inverse, p) - origin) / spacing;
				int index[3];
				float distance2 = 0;
				for(int i = 0; i < 3; ++i)
				{
					const float f = q.v[i];
					if(!(f > -0.5f && f < count.v[i] - 0.5f)) return;
					index[i] = static_cast<int>(f + 0.5f);
					const float delta = f - index[i];
					distance2 += delta * delta;
				}
				if(distance2 < 0.25f)
					mvOccupied[(index[2] * count.y + index[1]) * count.x + index[0]] = 1;
			};
			for(const auto& p : mvParticles) mark(p);
			for(const auto& p : mvNewParticles) mark(cVector3f(p.x, p.y, p.z));
			for(const auto& entry : mRigids)
			{
				const auto& rigid = entry.second;
				for(int i = 0; i < static_cast<int>(rigid.rest.size()); ++i)
				{
					const auto p = rigid.RestPoint(i);
					if(!rigid.soft) mark(cMath::MatrixMul(rigid.transform, p));
					else
					{
						const int j = rigid.soft->nearest[i];
						mark(cMath::MatrixMul(rigid.soft->poses[j], p - rigid.soft->centers[j]));
					}
				}
			}
		}

		static bool InNozzle(int x, int y)
		{
			const int width = iPhysicsWorld::FlexStreamWidth;
			const int dx = 2 * x + 1 - width, dy = 2 * y + 1 - width;
			return dx * dx + dy * dy <= width * width;
		}

		bool QueueFlow(int id, cFlexFlows::cFlow& flow, float dt, bool circular = false)
		{
			const auto& area = flow.area;
			const bool inflow = area.mBehavior == eFlexFlowBehavior_Inflow;
			const float spacing = mParams.fluidRestDistance;
			const int available = mlMaxParticles - mlRigidParticles -
				static_cast<int>(mvParticles.size() + mvNewParticles.size());
			double layers = 1;
			if(inflow)
			{
				// Consume whole layers even at capacity or behind an obstruction.
				// Keep only the fractional distance for the next running step.
				flow.distance += double(area.mfInitialVelocity) * dt;
				// A quick tap should emit a layer even at low speed.
				if(circular && !flow.seeded)
				{
					flow.distance = (std::max)(flow.distance, double(spacing));
					flow.seeded = true;
				}
				layers = std::floor(flow.distance / spacing);
				flow.distance -= layers * spacing;
				if(layers < 1 || !available) return true;
			}
			else
			{
				if(flow.seeded) return true;
				flow.seeded = true;
			}

			const cFlexGrid grid(area, spacing);
			uint64_t sites = grid.GetCount();
			if(circular)
			{
				sites = 0;
				for(int y = 0; y < grid.mvCount.y; ++y)
				for(int x = 0; x < grid.mvCount.x; ++x)
					if(InNozzle(x, y)) ++sites;
			}
			if(!sites || sites > static_cast<uint64_t>(available))
			{
				if(!inflow)
					Warning("FleX Geometry %d skipped (%llu particles, %d available).\n",
						id, static_cast<unsigned long long>(sites), available);
				return true;
			}

			cVector3l count = grid.mvCount;
			cVector3f origin = grid.GetLocalPosition(0, 0, 0);
			if(inflow)
			{
				count.z = static_cast<int>((std::min)(layers, double(available / sites)));
				origin.z += static_cast<float>(flow.distance);
			}
			GetParticles();
			if(mlPending) return false;
			mvOccupied.assign(count.x * count.y * count.z, 0);
			MarkOccupied(cMath::MatrixInverse(area.mtxTransform), origin, count);
			const cVector3f v = area.GetVelocity();
			const float invMass = FluidInvMass();
			int index = 0;
			for(int z = 0; z < count.z; ++z)
			for(int y = 0; y < count.y; ++y)
			for(int x = 0; x < count.x; ++x, ++index)
			{
				if(mvOccupied[index] || (circular && !InNozzle(x, y))) continue;
				const cVector3f local = origin + cVector3f(float(x), float(y), float(z)) * spacing;
				const cVector3f p = cMath::MatrixMul(area.mtxTransform, local);
				const cVector3f start = inflow ?
					cMath::MatrixMul(area.mtxTransform, grid.GetLocalPosition(x, y, 0)) : p;
				if(!Finite(p) || Drained(mvDrains, start, p)) continue;
				mvNewParticles.push_back({p.x, p.y, p.z, invMass});
				mvNewVelocities.push_back({v.x, v.y, v.z});
			}
			return true;
		}

		bool UpdateFlows(cFlexFlows* flows, float dt)
		{
			// Give the one-time fill priority. All sources share one upload.
			mvNewParticles.clear();
			mvNewVelocities.clear();
			if(flows)
			{
				for(auto behavior : {eFlexFlowBehavior_Geometry, eFlexFlowBehavior_Inflow})
				for(auto& entry : flows->areas)
					if(entry.second.area.mBehavior == behavior && !QueueFlow(entry.first, entry.second, dt))
						return false;
			}
			// A stream needs a fresh request every step. Retain only its fractional
			// layer between consecutive requests, never a backlog across pauses.
			if(mStream.area.mfInitialVelocity > 0)
			{
				if(!QueueFlow(0, mStream, dt, true)) return false;
				mStream.area.mfInitialVelocity = 0;
			}
			else
			{
				mStream.seeded = false;
				mStream.distance = 0;
			}

			if(!mvNewParticles.empty())
			{
				if(!SpawnBatch(static_cast<int>(mvParticles.size()), mvNewParticles, mvNewVelocities)) return false;
				for(const auto& p : mvNewParticles) mvParticles.emplace_back(p.x, p.y, p.z);
			}
			return true;
		}

		void PrepareDiffuse(const cFlexSettings& settings)
		{
			// FleX 1.2 can repeat the previous step's emission count at zero.
			// Use a high threshold to stop spawning while existing spray ages.
			mParams.diffuseThreshold = (std::numeric_limits<float>::max)();
			mParams.diffuseBuoyancy = settings.mfDiffuseBuoyancy;
			mParams.diffuseDrag = settings.mfDiffuseDrag;
			mParams.diffuseBallistic = settings.mlDiffuseBallistic;
			mParams.diffuseLifetime = settings.mfDiffuseLifetime;
			if(!settings.mbDiffuseParticles || !mlDiffuseCapacity || mvParticles.empty())
			{
				if(mbDiffuseActive) ClearDiffuse();
				return;
			}
			if(!mbDiffuseActive)
			{
				if(settings.mfDiffuseThreshold == 0) return;
				if(!mDiffusePositions.Reserve(*mpApi, mlDiffuseCapacity) ||
					!mDiffuseVelocities.Reserve(*mpApi, mlDiffuseCapacity) || !mDiffuseCount.Reserve(*mpApi, 1))
				{
					Warning("FleX diffuse readback unavailable. Disabling spray and foam for this solver.\n");
					mlDiffuseCapacity = 0;
					return;
				}
				mvDiffuse.reserve(mlDiffuseCapacity);
				mbDiffuseActive = true;
			}
			if(settings.mfDiffuseThreshold > 0) mParams.diffuseThreshold = settings.mfDiffuseThreshold;
		}

		void PrepareSurface(const cFlexSettings& settings)
		{
			mParams.smoothing = mParams.anisotropyScale = 0;
			if(!settings.mbSurfaceRendering || mvParticles.empty())
			{
				mvSurface.clear();
				return;
			}
			// Optional render buffers are acquired only for active fluid. A
			// failed allocation must never cause the world to lose its solver.
			if(settings.mfSmoothing > 0 && !mbSmoothFailed)
			{
				if(mpApi->GetSmoothParticles && mSmooth.Reserve(*mpApi, mlMaxParticles))
					mParams.smoothing = settings.mfSmoothing;
				else
				{
					mbSmoothFailed = true;
					Warning("FleX smoothing unavailable, using raw particle positions.\n");
				}
			}
			if(settings.mfAnisotropyScale > 0 && !mbAxesFailed)
			{
				if(mpApi->GetAnisotropy && mAxes[0].Reserve(*mpApi, mlMaxParticles)
					&& mAxes[1].Reserve(*mpApi, mlMaxParticles) && mAxes[2].Reserve(*mpApi, mlMaxParticles))
					mParams.anisotropyScale = settings.mfAnisotropyScale;
				else
				{
					mbAxesFailed = true;
					Warning("FleX anisotropy unavailable, using spherical fluid particles.\n");
				}
			}
		}

		// Reset a placement in its existing particle slots. Loading a map save
		// never needs to compact other instances or re-sample the mesh.
		bool PlaceRigid(cRigid& rigid, const cMatrixf& transform)
		{
			if(!IsRigidPose(transform)) return false;
			std::vector<cFloat4> positions;
			positions.reserve(rigid.rest.size());
			for(const auto& v : rigid.rest)
			{
				const cVector3f p = cMath::MatrixMul(transform, rigid.center + cVector3f(v.x, v.y, v.z));
				if(!Finite(p)) return false;
				positions.push_back({p.x, p.y, p.z, rigid.invMass});
			}
			if(!Spawn(rigid.first, positions, {})) return false;
			rigid.transform = transform;
			if(rigid.soft) rigid.soft->Reset(transform);
			rigid.linear = rigid.angular = cVector3f(0);
			mbRigidsDirty = true;
			return true;
		}

		bool Spawn(int first, const std::vector<cFloat4>& positions, cFloat3 velocity)
		{
			return SpawnBatch(first, positions, std::vector<cFloat3>(positions.size(), velocity));
		}

		bool SpawnBatch(int first, const std::vector<cFloat4>& positions, const std::vector<cFloat3>& velocities)
		{
			const int count = static_cast<int>(positions.size());
			if(!mSpawn.Write(*mpApi, positions) || !mVelocity.Write(*mpApi, velocities))
				return false;
			const NvFlexCopyDesc range = {0, first, count};
			mpApi->SetParticles(mpSolver, mSpawn.Get(), &range);
			mpApi->SetVelocities(mpSolver, mVelocity.Get(), &range);
			return true;
		}

		bool SyncRigids()
		{
			// Active indices list rigids first, then the dense fluid prefix.
			// Emission and clearing change only the active count. Rebuild the
			// phase and constraint arrays once after any batch of adds/removals.
			std::vector<int> active(mlMaxParticles);
			for(int i = 0; i < mlMaxParticles; ++i)
				active[i] = i < mlRigidParticles ? mlMaxParticles - mlRigidParticles + i : i - mlRigidParticles;
			std::vector<int> phases(mlMaxParticles, NvFlexMakePhase(0, eNvFlexPhaseSelfCollide | eNvFlexPhaseFluid));
			std::vector<cFloat4> restParticles;
			int group = 0;
			mRigidOffsets.data.push_back(0);
			auto finishCluster = [&](const cMatrixf& pose, float stiffness)
			{
				mRigidOffsets.data.push_back(static_cast<int>(mRigidIndices.data.size()));
				mStiffness.data.push_back(stiffness);
				mRigidRotations.data.push_back(cPose(pose).rotation);
				const auto center = pose.GetTranslation();
				mRigidTranslations.data.push_back({center.x, center.y, center.z});
			};
			for(const auto& entry : mRigids)
			{
				const cRigid& rigid = entry.second;
				// Each body has its own phase group. Soft bodies may fold onto
				// themselves but immediate neighbours in the rest mesh must not repel.
				const int channels = entry.first == mlHeldRigid ? eNvFlexPhaseShapeChannel0 : eNvFlexPhaseShapeChannelMask;
				const int flags = rigid.soft ? eNvFlexPhaseSelfCollide | eNvFlexPhaseSelfCollideFilter : 0;
				const int phase = NvFlexMakePhaseWithChannels(++group, flags, channels);
				std::fill_n(phases.begin() + rigid.first, rigid.rest.size(), phase);
				if(!rigid.soft)
				{
					int index = rigid.first;
					for(const auto& local : rigid.rest)
					{
						mRigidIndices.data.push_back(index++);
						mRigidRest.data.push_back(local);
					}
					finishCluster(rigid.MotionFrame(), rigid.stiffness);
					continue;
				}
				const auto& soft = *rigid.soft;
				if(restParticles.empty()) restParticles.resize(mlRigidParticles);
				const int start = rigid.first - (mlMaxParticles - mlRigidParticles);
				for(size_t i = 0; i < rigid.rest.size(); ++i)
				{
					const auto& p = rigid.rest[i];
					restParticles[start + i] = {p.x, p.y, p.z, rigid.invMass};
				}
				for(size_t i = 0; i < soft.clusters.size(); ++i)
				{
					for(int j : soft.clusters[i])
					{
						mRigidIndices.data.push_back(rigid.first + j);
						const auto local = rigid.RestPoint(j) - soft.centers[i];
						mRigidRest.data.push_back({local.x, local.y, local.z});
					}
					finishCluster(soft.poses[i], rigid.stiffness);
				}
			}
			if(!restParticles.empty())
			{
				if(!mRestParticles.Write(*mpApi, restParticles)) return false;
				const NvFlexCopyDesc range = {0, mlMaxParticles - mlRigidParticles, mlRigidParticles};
				mpApi->SetRestParticles(mpSolver, mRestParticles.Get(), &range);
			}
			// A sample may occur in many clusters but consumes just one slot.
			const int numClusters = static_cast<int>(mStiffness.data.size());
			const int numIndices = static_cast<int>(mRigidIndices.data.size());
			if(!mActive.Write(*mpApi, active) || !mPhases.Write(*mpApi, phases)
				|| !mRigidOffsets.Upload(*mpApi) || !mRigidIndices.Upload(*mpApi)
				|| !mRigidRest.Upload(*mpApi) || !mStiffness.Upload(*mpApi)
				|| !mRigidRotations.Upload(*mpApi) || !mRigidTranslations.Upload(*mpApi)) return false;
			mpApi->SetActive(mpSolver, mActive.Get(), nullptr);
			mpApi->SetPhases(mpSolver, mPhases.Get(), nullptr);
			// A zero count also clears the old constraints after the last removal.
			if(mRigidIndices.buffer.Get())
				mpApi->SetRigids(mpSolver, mRigidOffsets.buffer.Get(), mRigidIndices.buffer.Get(),
					mRigidRest.buffer.Get(), nullptr, mStiffness.buffer.Get(), nullptr, nullptr,
					mRigidRotations.buffer.Get(), mRigidTranslations.buffer.Get(), numClusters, numIndices);
			mbRigidsDirty = false;
			return true;
		}

		bool ReadRigidPoses(float dt)
		{
			const cFloat4* rotations = mRigidRotations.buffer.Map();
			if(!rotations) return false;
			const cFloat3* translations = mRigidTranslations.buffer.Map();
			if(!translations)
			{
				mRigidRotations.buffer.Unmap();
				return false;
			}
			auto readPose = [&](cMatrixf& pose)
			{
				const cFloat4& r = *rotations++;
				const cFloat3& t = *translations++;
				const float norm2 = r.x*r.x + r.y*r.y + r.z*r.z + r.w*r.w;
				if(!std::isfinite(norm2) || norm2 < 1e-8f) return false;

				cQuaternion q(r.w, r.x, r.y, r.z);
				q.Normalize();
				pose = cMatrixf::Identity;
				q.ToRotationMatrix(pose);
				pose.SetTranslation(cVector3f(t.x, t.y, t.z));
				return Finite(pose.GetTranslation());
			};
			bool valid = true;
			for(auto& entry : mRigids)
			{
				cRigid& rigid = entry.second;
				const auto previous = rigid.MotionFrame();
				cMatrixf pose;
				cVector3f localCenter = rigid.center;
				if(rigid.soft)
				{
					auto& soft = *rigid.soft;
					for(auto& cluster : soft.poses)
						if(!readPose(cluster)) { valid = false; break; }
					if(!valid) break;
					pose = soft.poses[soft.root];
					localCenter = soft.centers[soft.root];
				}
				else if(!readPose(pose)) { valid = false; break; }
				// The visible pivot follows the root. The PID uses the picked
				// cluster's motion, independently of where the pivot is located.
				const auto pivot = pose.GetTranslation() - cMath::MatrixMul3x3(pose, localCenter);
				if(!Finite(pivot)) { valid = false; break; }
				pose.SetTranslation(pivot);
				rigid.transform = pose;
				const auto current = rigid.MotionFrame();
				rigid.linear = (current.GetTranslation() - previous.GetTranslation()) / dt;
				cQuaternion delta(cMath::MatrixMul(current.GetRotation(), previous.GetRotation().GetTranspose()));
				if(delta.w < 0) delta = delta * -1.0f; // shortest world-space arc
				const float sine = delta.v.Length();
				const float scale = sine < 1e-6f ? 2.0f : 2.0f * std::atan2(sine, delta.w) / sine;
				rigid.angular = delta.v * (scale / dt);
				if(!Finite(rigid.linear) || !Finite(rigid.angular)) { valid = false; break; }
			}
			mRigidTranslations.buffer.Unmap();
			mRigidRotations.buffer.Unmap();
			if(!valid) Warning("FleX returned an invalid rigid body transform.\n");
			return valid;
		}

		void ReleaseMeshes()
		{
			for(auto id : mvRetired) mpApi->DestroyTriangleMesh(mpApi->mpLibrary, id);
			mvRetired.clear();
		}

		bool UploadMesh(const cFlexGeometry& mesh, NvFlexTriangleMeshGeometry& result)
		{
			cVector3f lower = mesh.mvVertices.front(), upper = lower;
			std::vector<cFloat4> vertices;
			vertices.reserve(mesh.mvVertices.size());
			for(const auto& v : mesh.mvVertices)
			{
				vertices.push_back({v.x, v.y, v.z, 0});
				lower = cMath::Vector3Min(lower, v);
				upper = cMath::Vector3Max(upper, v);
			}

			cBuffer<cFloat4> vertexBuffer;
			cBuffer<int> indexBuffer;
			if(!vertexBuffer.Write(*mpApi, vertices) || !indexBuffer.Write(*mpApi, mesh.mvIndices)) return false;
			result.scale[0] = result.scale[1] = result.scale[2] = 1;
			result.mesh = mpApi->CreateTriangleMesh(mpApi->mpLibrary);
			if(!result.mesh) return false;
			mpApi->UpdateTriangleMesh(mpApi->mpLibrary, result.mesh, vertexBuffer.Get(), indexBuffer.Get(),
				static_cast<int>(vertices.size()), static_cast<int>(mesh.mvIndices.size() / 3), lower.v, upper.v);
			return true;
		}

		bool AddBody(iPhysicsBody* body, cBody& entry)
		{
			entry.transform = body->GetLocalMatrix();
			std::vector<cFlexGeometry> geometry;
			ExtractFlexGeometry(body->GetShape(), geometry);
			for(const auto& g : geometry)
			{
				cShape s;
				s.offset = g.mtxOffset;
				switch(g.mType)
				{
				case cFlexGeometry::Box:
					s.type = eNvFlexShapeBox;
					for(int i = 0; i < 3; ++i) s.geometry.box.halfExtents[i] = g.mvSize.v[i];
					break;
				case cFlexGeometry::Sphere:
					s.type = eNvFlexShapeSphere;
					s.geometry.sphere.radius = g.mvSize.x;
					break;
				case cFlexGeometry::Capsule:
					s.type = eNvFlexShapeCapsule;
					s.geometry.capsule = {g.mvSize.x, g.mvSize.y};
					break;
				case cFlexGeometry::Mesh:
					s.type = eNvFlexShapeTriangleMesh;
					if(!UploadMesh(g, s.geometry.triMesh)) return false;
					break;
				}
				s.previous = s.current = cPose(cMath::MatrixMul(entry.transform, s.offset));
				entry.shapes.push_back(s);
			}
			entry.initialized = true;
			mbDirty = true;
			return true;
		}

		bool SyncBodies(iPhysicsWorld& world)
		{
			auto it = world.GetBodyIterator();
			while(it.HasNext())
			{
				iPhysicsBody* body = it.Next();
				// Sleeping bodies still collide. Inactive bodies and triggers do not.
				if(!CollidesWithFluid(body, world.GetFlexSettings().mbPlayerCollision))
				{
					ForgetBody(body);
					continue;
				}

				cBody& entry = mBodies[body];
				if(!entry.initialized && !AddBody(body, entry)) return false;
				const bool moved = entry.transform != body->GetLocalMatrix();
				const bool dynamic = body->GetMass() > 0 || body->IsCharacter() || moved;
				// Send a stationary pose pair once when motion stops, so FleX
				// stops applying the last velocity. Leave static transforms cached.
				if(moved || entry.movedLastTick)
				{
					// Character teleports reset GetLastPosition. Don't sweep a
					// player or enemy through the entire map on respawn.
					cVector3f correction(0);
					if(moved && body->IsCharacter() && body->GetCharacterBody())
						correction = body->GetCharacterBody()->GetLastPosition() - entry.transform.GetTranslation();
					entry.transform = body->GetLocalMatrix();
					for(auto& s : entry.shapes)
					{
						s.previous = s.current;
						s.previous.position.x += correction.x;
						s.previous.position.y += correction.y;
						s.previous.position.z += correction.z;
						if(moved) s.current = cPose(cMath::MatrixMul(entry.transform, s.offset));
						if(mbWasPaused) s.previous = s.current;
					}
					mbDirty = true;
				}
				if(dynamic != entry.dynamic) mbDirty = true;
				entry.movedLastTick = moved;
				entry.dynamic = dynamic;
			}
			if(!mbDirty) return true;

			mbDirty = false;
			for(const auto& pair : mBodies)
			{
				const cBody& entry = pair.second;
				for(const auto& s : entry.shapes)
				{
					mGeometry.data.push_back(s.geometry);
					mPositions.data.push_back(s.current.position);
					mRotations.data.push_back(s.current.rotation);
					mPreviousPositions.data.push_back(s.previous.position);
					mPreviousRotations.data.push_back(s.previous.rotation);
					const int channels = mpHolder && pair.first->GetCharacterBody() == mpHolder
						? eNvFlexPhaseShapeChannel1 : eNvFlexPhaseShapeChannelMask;
					mFlags.data.push_back(NvFlexMakeShapeFlagsWithChannels(s.type, entry.dynamic, channels));
				}
			}
			const int count = static_cast<int>(mGeometry.data.size());
			if(!mGeometry.Upload(*mpApi) || !mPositions.Upload(*mpApi) || !mRotations.Upload(*mpApi)
				|| !mPreviousPositions.Upload(*mpApi) || !mPreviousRotations.Upload(*mpApi)
				|| !mFlags.Upload(*mpApi)) return false;

			mpApi->SetShapes(mpSolver, mGeometry.buffer.Get(), mPositions.buffer.Get(), mRotations.buffer.Get(),
				mPreviousPositions.buffer.Get(), mPreviousRotations.buffer.Get(), mFlags.buffer.Get(), count);
			if(!mvRetired.empty())
			{
				GetParticles(); // Complete any outstanding use of the old shapes before freeing their meshes.
				ReleaseMeshes();
			}
			return true;
		}

		// Declared first so the SDK outlives all buffers.
		std::shared_ptr<cRuntime> mpApi;
		const int mlMaxParticles;
		NvFlexSolver* mpSolver = nullptr;
		NvFlexParams mParams = {};
		std::vector<cVector3f> mvParticles;
		cFlexFlows::cFlow mStream;
		struct cHeldSample
		{
			int index, site;
			bool operator<(const cHeldSample& other) const { return index < other.index; }
		};
		std::vector<cHeldSample> mvHeldFluid;
		std::vector<cVector3f> mvBallSites;
		std::vector<std::pair<float, int>> mvNearby;
		float mfGatherRadius = 0, mfGatherCredit = 0;
		size_t mlGatherStart = 0;
		cVector3f mvHoldTarget;
		cBuffer<cFloat3> mHeldVelocity;
		std::vector<cDrain> mvDrains, mvLastDrains;
		std::vector<cVector3f> mvPrevious;
		std::vector<unsigned char> mvRemoved, mvOccupied;
		std::vector<cFloat4> mvNewParticles;
		std::vector<cFloat3> mvNewVelocities;
		int mlPending = 0;
		std::vector<cFlexSurfaceParticle> mvSurface;
		int mlSurfacePending = 0;
		bool mbSmoothFailed = false, mbAxesFailed = false;
		cBuffer<cFloat4> mSmooth, mAxes[3];
		int mlDiffuseCapacity = 0, mlActiveDiffuse = 0;
		bool mbDiffuseActive = false, mbDiffusePending = false;
		std::vector<cFlexDiffuseParticle> mvDiffuse;
		cBuffer<cFloat4> mDiffusePositions, mDiffuseVelocities;
		cBuffer<int> mDiffuseCount;
		cBuffer<cFloat4> mSpawn, mReadback;
		cBuffer<cFloat3> mVelocity;
		cBuffer<int> mPhases, mActive;

		std::map<int, cRigid> mRigids;
		int mlHeldRigid = 0;
		iCharacterBody* mpHolder = nullptr;
		int mlNextHandle = 1;
		int mlRigidParticles = 0;
		bool mbRigidsDirty = true;
		cBuffer<cFloat4, eNvFlexBufferDevice> mMovePositions;
		cBuffer<cFloat3, eNvFlexBufferDevice> mMoveVelocities;
		cUploadArray<int> mRigidOffsets, mRigidIndices;
		cUploadArray<float> mStiffness;
		cUploadArray<cFloat3> mRigidRest, mRigidTranslations;
		cUploadArray<cFloat4> mRigidRotations;
		cBuffer<cFloat4> mRestParticles;

		std::unordered_map<iPhysicsBody*, cBody> mBodies;
		std::vector<NvFlexTriangleMeshId> mvRetired;
		bool mbDirty = false;
		bool mbWasPaused = false;
		cUploadArray<NvFlexCollisionGeometry> mGeometry;
		cUploadArray<cFloat4> mPositions, mRotations, mPreviousPositions, mPreviousRotations;
		cUploadArray<int> mFlags;
	};
}

	std::unique_ptr<iFlexWorld> iFlexWorld::Create(const cFlexSettings& settings)
	{
		if(!settings.IsValid()) return nullptr;
		const int maxParticles = settings.mlMaxParticles;
		auto runtime = flex::cRuntime::Acquire();
		if(!runtime) return nullptr;
		auto solver = std::make_unique<flex::cWorldSolver>(runtime, maxParticles);
		if(!solver->Init(settings))
		{
			Warning("FleX solver creation failed for %d particles.\n", maxParticles);
			return nullptr;
		}
		return solver;
	}
}

#else

namespace hpl {
	std::unique_ptr<iFlexWorld> iFlexWorld::Create(const cFlexSettings&)
	{
		Warning("FleX unavailable. Run HPL2/dependencies/Setup-FleX.ps1 and rebuild x64.\n");
		return nullptr;
	}
}
#endif
