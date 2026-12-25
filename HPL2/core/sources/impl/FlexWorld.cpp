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

	// FleX consumes six parallel arrays, with a single count for all shapes.
	template<class T> struct cShapeArray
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
		explicit cWorldSolver(const std::shared_ptr<cRuntime>& runtime) : mpApi(runtime) {}

		~cWorldSolver() override
		{
			if(mpSolver) mpApi->DestroySolver(mpSolver);
			while(!mBodies.empty()) ForgetBody(mBodies.begin()->first);
			ReleaseMeshes();
		}

		bool Init()
		{
			NvFlexSolverDesc desc;
			mpApi->SetSolverDescDefaults(&desc);
			desc.maxParticles = MaxParticles;
			desc.maxDiffuseParticles = 0;
			desc.maxNeighborsPerParticle = 96;
			mpSolver = mpApi->CreateSolver(mpApi->mpLibrary, &desc);
			if(!mpSolver || !mReadback.Reserve(*mpApi, MaxParticles)) return false;

			// The active set is a dense prefix. Appending particles only needs
			// a range upload and an updated count, never a velocity round trip.
			std::vector<int> indices(MaxParticles);
			for(int i = 0; i < MaxParticles; ++i) indices[i] = i;
			if(!mActive.Write(*mpApi, indices)) return false;
			mpApi->SetActive(mpSolver, mActive.Get(), nullptr);

			const int phase = NvFlexMakePhase(0, eNvFlexPhaseSelfCollide | eNvFlexPhaseFluid);
			if(!mPhases.Write(*mpApi, std::vector<int>(MaxParticles, phase))) return false;
			mpApi->SetPhases(mpSolver, mPhases.Get(), nullptr);

			// In metres. Leave numPlanes zero: even the floor comes from Newton.
			mParams.numIterations = 4;
			mParams.radius = 0.1f;
			mParams.fluidRestDistance = mParams.solidRestDistance = iPhysicsWorld::FlexSpacing;
			mParams.collisionDistance = 0.5f * mParams.fluidRestDistance;
			mParams.shapeCollisionMargin = 0.5f * mParams.collisionDistance;
			mParams.dynamicFriction = 0.1f;
			mParams.maxSpeed = 15;
			mParams.maxAcceleration = 100;
			mParams.buoyancy = 1;
			mParams.solidPressure = 1;
			mParams.cohesion = 0.025f;
			mParams.viscosity = 0.1f;
			mParams.relaxationMode = eNvFlexRelaxationLocal;
			mParams.relaxationFactor = 1;
			return true;
		}

		bool Emit(const cVector3f& center, const cVector3f& velocity, int side) override
		{
			const int first = static_cast<int>(mvParticles.size());
			const int count = side * side * side;
			if(first + count > MaxParticles)
			{
				Warning("FleX capacity reached (%d particles).\n", MaxParticles);
				return false;
			}

			const float spacing = iPhysicsWorld::FlexSpacing;
			const cVector3f origin = center - cVector3f(0.5f * (side - 1) * spacing);
			std::vector<cFloat4> positions;
			positions.reserve(count);
			for(int z = 0; z < side; ++z)
			for(int y = 0; y < side; ++y)
			for(int x = 0; x < side; ++x)
			{
				const cVector3f p = origin + cVector3f(float(x), float(y), float(z)) * spacing;
				positions.push_back({p.x, p.y, p.z, 1});
			}
			const cFloat3 v = {velocity.x, velocity.y, velocity.z};
			if(!mSpawn.Write(*mpApi, positions) || !mVelocity.Write(*mpApi, std::vector<cFloat3>(count, v)))
				return false;

			const NvFlexCopyDesc range = {0, first, count};
			mpApi->SetParticles(mpSolver, mSpawn.Get(), &range);
			mpApi->SetVelocities(mpSolver, mVelocity.Get(), &range);
			mpApi->SetActiveCount(mpSolver, first + count);
			for(const auto& p : positions) mvParticles.emplace_back(p.x, p.y, p.z);
			Log("FleX: emitted %d particles (%d active).\n", count, first + count);
			return true;
		}

		bool Update(iPhysicsWorld& world, float dt) override
		{
			if(mvParticles.empty()) return true;
			if(!SyncBodies(world)) return false;
			const cVector3f gravity = world.GetGravity();
			for(int i = 0; i < 3; ++i) mParams.gravity[i] = gravity.v[i];
			mpApi->SetParams(mpSolver, &mParams);
			mpApi->UpdateSolver(mpSolver, dt, 3, false);

			// Queue the download. Only wait for it if a consumer requests the
			// result. Multiple physics ticks can precede a single rendered frame.
			mlPending = static_cast<int>(mvParticles.size());
			const NvFlexCopyDesc range = {0, 0, mlPending};
			mpApi->GetParticles(mpSolver, mReadback.Get(), &range);
			mpApi->Flush(mpApi->mpLibrary);
			return true;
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
				if(!body->IsActive() || !body->GetCollide() || !body->GetCollideFlags())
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
					mFlags.data.push_back(NvFlexMakeShapeFlags(s.type, entry.dynamic));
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
		NvFlexSolver* mpSolver = nullptr;
		NvFlexParams mParams = {};
		std::vector<cVector3f> mvParticles;
		int mlPending = 0;
		cBuffer<cFloat4> mSpawn, mReadback;
		cBuffer<cFloat3> mVelocity;
		cBuffer<int> mPhases, mActive;

		std::unordered_map<iPhysicsBody*, cBody> mBodies;
		std::vector<NvFlexTriangleMeshId> mvRetired;
		bool mbDirty = false;
		cShapeArray<NvFlexCollisionGeometry> mGeometry;
		cShapeArray<cFloat4> mPositions, mRotations, mPreviousPositions, mPreviousRotations;
		cShapeArray<int> mFlags;
	};
}

	std::unique_ptr<iFlexWorld> iFlexWorld::Create()
	{
		auto runtime = flex::cRuntime::Acquire();
		if(!runtime) return nullptr;
		auto solver = std::make_unique<flex::cWorldSolver>(runtime);
		if(!solver->Init())
		{
			Warning("FleX solver creation failed.\n");
			return nullptr;
		}
		return solver;
	}
}

#else

namespace hpl {
	std::unique_ptr<iFlexWorld> iFlexWorld::Create()
	{
		Warning("FleX unavailable. Run HPL2/dependencies/Setup-FleX.ps1 and rebuild x64.\n");
		return nullptr;
	}
}
#endif
