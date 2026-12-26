// SPDX-License-Identifier: GPL-3.0-or-later

#include "impl/FlexWorld.h"
#include "system/LowLevelSystem.h"

#ifdef HPL_USE_FLEX

#include "impl/FlexGeometryNewton.h"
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

	struct cRigid
	{
		int first;
		float stiffness, invMass;
		cVector3f center;
		cMatrixf transform;
		cMatrixf inertia = cMatrixf::Zero;
		cVector3f linear, angular;
		std::vector<cFloat3> rest;
	};

	static bool Finite(const cVector3f& v)
	{
		return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
	}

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
			desc.maxDiffuseParticles = 0;
			desc.maxNeighborsPerParticle = cFlexSettings::MaxNeighborsPerParticle;
			mpSolver = mpApi->CreateSolver(mpApi->mpLibrary, &desc);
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

		void ClearFluid() override
		{
			mlPending = mlSurfacePending = 0;
			mvParticles.clear();
			mvPrevious.clear();
			mvSurface.clear();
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
			const cMatrixf rotation = rigid.transform.GetRotation();
			motion.mfMass = static_cast<float>(rigid.rest.size()) / rigid.invMass;
			motion.mtxTransform = rotation;
			motion.mtxTransform.SetTranslation(cMath::MatrixMul(rigid.transform, rigid.center));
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
			const int count = static_cast<int>(rigid.rest.size());
			if(!mVelocity.Reserve(*mpApi, count)) return false;
			cFloat3* velocities = mVelocity.Map();
			if(!velocities) return false;
			// Each point follows v + omega x r. Leave positions and constraints
			// to the solver so contact with geometry, fluid and other rigids persists.
			for(int i = 0; i < count; ++i)
			{
				const auto& p = rigid.rest[i];
				const auto r = cMath::MatrixMul3x3(rigid.transform, cVector3f(p.x, p.y, p.z));
				const auto v = linear + cMath::Vector3Cross(angular, r);
				if(!Finite(v))
				{
					mVelocity.Unmap();
					return false;
				}
				velocities[i] = {v.x, v.y, v.z};
			}
			mVelocity.Unmap();
			const NvFlexCopyDesc range = {0, rigid.first, count};
			mpApi->SetVelocities(mpSolver, mVelocity.Get(), &range);
			rigid.linear = linear;
			rigid.angular = angular;
			return true;
		}

		bool SetHeldRigid(int handle, iCharacterBody* player) override
		{
			if(handle ? (!player || mRigids.find(handle) == mRigids.end()) : player != nullptr) return false;
			if(mlHeldRigid == handle && mpHolder == player) return true;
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
			const auto& settings = world.GetFlexSettings();
			dt *= settings.mfTimeScale;
			// Newton keeps moving during a FleX pause. Do not integrate a zero step
			// or infer velocities from all the motion that occurred while paused.
			if(dt <= 0)
			{
				mbWasPaused = true;
				return true;
			}
			if((flows || !mvDrains.empty()) && !DrainFluid(flows)) return false;
			if(flows && !UpdateFlows(*flows, dt)) return false;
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
			mpApi->SetActiveCount(mpSolver, mlRigidParticles + static_cast<int>(mvParticles.size()));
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
			mpApi->Flush(mpApi->mpLibrary);
			return !HasRigids() || ReadRigidPoses(dt);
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
				tail += run;
				i += run;
			}
			mvParticles.resize(remaining);
			mvSurface.clear();
			mlSurfacePending = 0;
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
				for(const auto& v : rigid.rest)
					mark(cMath::MatrixMul(rigid.transform, rigid.center + cVector3f(v.x, v.y, v.z)));
			}
		}

		bool QueueFlow(int id, cFlexFlows::cFlow& flow, float dt)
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
			const uint64_t sites = grid.GetCount();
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
				if(mvOccupied[index]) continue;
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

		bool UpdateFlows(cFlexFlows& flows, float dt)
		{
			// Give the one-time fill priority. All sources share one upload.
			mvNewParticles.clear();
			mvNewVelocities.clear();
			for(auto behavior : {eFlexFlowBehavior_Geometry, eFlexFlowBehavior_Inflow})
			for(auto& entry : flows.areas)
				if(entry.second.area.mBehavior == behavior && !QueueFlow(entry.first, entry.second, dt))
					return false;

			if(!mvNewParticles.empty())
			{
				if(!SpawnBatch(static_cast<int>(mvParticles.size()), mvNewParticles, mvNewVelocities)) return false;
				for(const auto& p : mvNewParticles) mvParticles.emplace_back(p.x, p.y, p.z);
			}
			return true;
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
			int group = 0;
			mRigidOffsets.data.push_back(0);
			for(const auto& entry : mRigids)
			{
				const cRigid& rigid = entry.second;
				// Different groups collide. Particles in one rigid never collide with each other.
				// The holder's mirrored character shape alone uses channel 1.
				// Ordinary shapes and all other particles keep all channels.
				const int channels = entry.first == mlHeldRigid ? eNvFlexPhaseShapeChannel0 : eNvFlexPhaseShapeChannelMask;
				const int phase = NvFlexMakePhaseWithChannels(++group, 0, channels);
				int index = rigid.first;
				for(const auto& local : rigid.rest)
				{
					phases[index] = phase;
					mRigidIndices.data.push_back(index++);
					mRigidRest.data.push_back(local);
				}
				mRigidOffsets.data.push_back(static_cast<int>(mRigidIndices.data.size()));
				mStiffness.data.push_back(rigid.stiffness);
				mRigidRotations.data.push_back(cPose(rigid.transform).rotation);
				const cVector3f center = cMath::MatrixMul(rigid.transform, rigid.center);
				mRigidTranslations.data.push_back({center.x, center.y, center.z});
			}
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
					mRigidRotations.buffer.Get(), mRigidTranslations.buffer.Get(), group, mlRigidParticles);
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
			bool valid = true;
			for(auto& entry : mRigids)
			{
				cRigid& rigid = entry.second;
				const cFloat4& r = *rotations++;
				const cFloat3& t = *translations++;
				const float norm2 = r.x*r.x + r.y*r.y + r.z*r.z + r.w*r.w;
				if(!std::isfinite(norm2) || norm2 < 1e-8f) { valid = false; break; }

				cQuaternion q(r.w, r.x, r.y, r.z);
				q.Normalize();
				// FleX reports the center of mass. Mesh origins can be anywhere,
				// including at the base of the object.
				cMatrixf pose = cMatrixf::Identity;
				q.ToRotationMatrix(pose);
				// Use the two most recent solved poses, including contact response,
				// without a second GPU readback of individual particle velocities.
				const cVector3f center(t.x, t.y, t.z);
				rigid.linear = (center - cMath::MatrixMul(rigid.transform, rigid.center)) / dt;
				cQuaternion delta(cMath::MatrixMul(pose, rigid.transform.GetRotation().GetTranspose()));
				if(delta.w < 0) delta = delta * -1.0f; // shortest world-space arc
				const float sine = delta.v.Length();
				const float scale = sine < 1e-6f ? 2.0f : 2.0f * std::atan2(sine, delta.w) / sine;
				rigid.angular = delta.v * (scale / dt);
				if(!Finite(rigid.linear) || !Finite(rigid.angular)) { valid = false; break; }
				const cVector3f pivot = cVector3f(t.x, t.y, t.z) - cMath::MatrixMul3x3(pose, rigid.center);
				if(!Finite(pivot)) { valid = false; break; }
				pose.SetTranslation(pivot);
				rigid.transform = pose;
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
				if(!body->IsActive() || !body->GetCollide() || !body->GetCollideFlags() ||
				   (!world.GetFlexSettings().mbPlayerCollision && body->GetCharacterBody() &&
				    body->GetCharacterBody()->IsFlexPlayer()))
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
