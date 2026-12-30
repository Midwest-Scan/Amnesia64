// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "physics/FlexArea.h"
#include <map>
#include <memory>

namespace hpl {

	struct cFlexSettings;
	struct cFlexSoftMesh;
	struct cFlexParticleStats;
	struct cFlexRigidMotion;
	struct cFlexSurfaceParticle;
	struct cFlexDiffuseParticle;
	class iCharacterBody;
	class iPhysicsBody;
	class iPhysicsWorld;

	// A fluid-only solver may be recreated on clear. Keep each area's
	// activation and emission clock with the world, outside the solver.
	struct cFlexFlows
	{
		struct cFlow
		{
			cFlexArea area;
			double distance = 0;
			bool seeded = false;
		};
		std::map<int, cFlow> areas;
	};

	// No SDK types or runtime dependencies in the public physics interface.
	class iFlexWorld
	{
	public:
		static std::unique_ptr<iFlexWorld> Create(const cFlexSettings& aSettings);
		virtual ~iFlexWorld() = default;
		virtual bool Emit(const cVector3f& avCenter, const cVector3f& avVelocity, int alSide) = 0;
		virtual bool QueueStream(const cMatrixf& aNozzle, float afSpeed) = 0;
		virtual bool BeginFluidGrab(const cVector3f& avOrigin, const cVector3f& avDirection, float& afDistance) = 0;
		virtual bool MoveFluidGrab(const cVector3f& avTarget) = 0;
		virtual void ReleaseFluidGrab(const cVector3f& avVelocity) = 0;
		virtual void ClearFluid() = 0;
		virtual void ClearDiffuse() = 0;
		// Samples include asset scale. Transform is the mesh pivot's world pose.
		virtual int AddRigid(const std::vector<cVector3f>& avLocalParticles, const cMatrixf& aTransform,
							 float afMass, float afStiffness) = 0;
		virtual int AddSoft(const cFlexSoftMesh& aMesh, const cMatrixf& aTransform, float afMass, float afStiffness) = 0;
		virtual const std::vector<cMatrixf>* GetClusterPoses(int alHandle) const = 0;
		virtual bool GetRigidTransform(int alHandle, cMatrixf& aTransform) = 0;
		// The same handle controls either kind of solid. During a soft grab
		// report the motion of the picked cluster to the interaction controller.
		virtual bool GetRigidMotion(int alHandle, cFlexRigidMotion& aMotion) = 0;
		virtual bool SetRigidVelocity(int alHandle, const cVector3f& avLinear, const cVector3f& avAngular) = 0;
		virtual bool SetHeldRigid(int alHandle, iCharacterBody* apPlayer, const cVector3f* apHit = nullptr) = 0;
		virtual bool ResetRigid(int alHandle, const cMatrixf& aTransform) = 0;
		virtual void RemoveRigid(int alHandle) = 0;
		virtual bool HasRigids() const = 0;
		virtual bool Update(iPhysicsWorld& aWorld, float afTimeStep, cFlexFlows* apFlows = nullptr) = 0;
		virtual void ForgetBody(iPhysicsBody* apBody) = 0;
		virtual cFlexParticleStats GetParticleStats() = 0;
		virtual const std::vector<cVector3f>& GetParticles() = 0;
		virtual const std::vector<cFlexSurfaceParticle>& GetSurfaceParticles() = 0;
		virtual const std::vector<cFlexDiffuseParticle>& GetDiffuseParticles() = 0;
	};
}
