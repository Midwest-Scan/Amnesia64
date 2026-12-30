/*
 * Copyright © 2009-2020 Frictional Games
 * 
 * This file is part of Amnesia: The Dark Descent.
 * 
 * Amnesia: The Dark Descent is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version. 

 * Amnesia: The Dark Descent is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 * 
 * You should have received a copy of the GNU General Public License
 * along with Amnesia: The Dark Descent.  If not, see <https://www.gnu.org/licenses/>.
 */

#include "physics/PhysicsWorld.h"
#include "physics/Physics.h"
#include "impl/FlexWorld.h"
#include "impl/FlexMesh.h"
#include "impl/FlexSkin.h"
#include "resources/EntityLoader_Flex.h"

#include "physics/CollideShape.h"
#include "physics/PhysicsBody.h"
#include "physics/PhysicsMaterial.h"
#include "physics/CharacterBody.h"
#include "physics/PhysicsJoint.h"
#include "physics/PhysicsController.h"
#include "physics/PhysicsRope.h"
#include "physics/SurfaceData.h"
#include "system/LowLevelSystem.h"
#include "system/System.h"
#include "math/Math.h"
#include "graphics/LowLevelGraphics.h"
#include "graphics/Mesh.h"
#include "scene/World.h"
#include "scene/MeshEntity.h"
#include "scene/SubMeshEntity.h"
#include "graphics/SubMesh.h"
#include "system/Platform.h"
#include "scene/SoundEntity.h"

namespace hpl {

	// Sample data is shared per world. Deformed vertices belong to each instance.
	class cFlexBindings
	{
	public:
		explicit cFlexBindings(const cFlexSettings& settings) : cache(settings.mlMaxParticles, settings.GetSpacing()) {}

		struct cInstance
		{
			int handle;
			cMatrixf initial, pose, scale;
			bool grabbable;
			std::unique_ptr<cFlexSkin> skin;

			void ApplyPose(cMeshEntity* entity, iFlexWorld& solver)
			{
				entity->SetMatrix(cMath::MatrixMul(pose, scale));
				if(skin)
				{
					const auto* clusters = solver.GetClusterPoses(handle);
					if(clusters) skin->Update(*clusters, pose);
				}
			}
		};
		cFlexMeshCache cache;
		std::map<cMeshEntity*, cInstance> instances;
	};

	//////////////////////////////////////////////////////////////////////////
	// CONSTRUCTORS
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	iPhysicsWorld::iPhysicsWorld()
	{
		mbLogDebug = false;
	}

	//-----------------------------------------------------------------------

	iPhysicsWorld::~iPhysicsWorld()
	{
		
	}

	//-----------------------------------------------------------------------

	//////////////////////////////////////////////////////////////////////////
	// PUBLIC METHODS
	//////////////////////////////////////////////////////////////////////////
	
	//-----------------------------------------------------------------------

	void iPhysicsWorld::Update(float afTimeStep)
	{
		//Clear all contact points.
		mvContactPoints.clear();

		////////////////////////////////////
		//Update controllers
		for(tPhysicsControllerListIt CtrlIt = mlstControllers.begin(); CtrlIt != mlstControllers.end(); ++CtrlIt)
		{
			iPhysicsController *pCtrl = *CtrlIt;

			pCtrl->Update(afTimeStep);
		}

		////////////////////////////////////
		//Update Ropes before simulate
		for(tPhysicsRopeListIt it = mlstRopes.begin(); it != mlstRopes.end(); ++it)
		{
			iPhysicsRope *pRope = *it;
			
			pRope->UpdateBeforeSimulate(afTimeStep);
		}

		////////////////////////////////////
		//Update character bodies
		START_TIMING(PhysicsCharacters)		
		for(tCharacterBodyListIt CharIt = mlstCharBodies.begin(); CharIt != mlstCharBodies.end(); ++CharIt)
		{
			iCharacterBody *pBody = *CharIt;

			pBody->Update(afTimeStep);
		}
		STOP_TIMING(PhysicsCharacters)

		
		////////////////////////////////////
		//Update the rigid bodies before simulation.
		START_TIMING(BodyBeforeSimulate)
		tPhysicsBodyList lstRemoveUpdateBodies;
		for(tPhysicsBodySetIt BodyIt = m_setUpdateBodies.begin(); BodyIt != m_setUpdateBodies.end(); ++BodyIt)
		{
			iPhysicsBody *pBody = *BodyIt;

			if(pBody->UpdateBeforeSimulate(afTimeStep)==false)
			{
				//Add to remove list
				lstRemoveUpdateBodies.push_back(pBody);
			}
		}
				
		//Iterate remove list and remove all bodies in it from the update list.
        if(lstRemoveUpdateBodies.empty()==false)
		{
			for(tPhysicsBodyListIt it = lstRemoveUpdateBodies.begin(); it != lstRemoveUpdateBodies.end(); ++it)
			{
				iPhysicsBody *pBody = *it;

				RemoveBodyFromUpdateList(pBody, false);
			}
		}
		STOP_TIMING(BodyBeforeSimulate)
		

		////////////////////////////////////
		//Simulate the physics
		START_TIMING(Simulate)				
		Simulate(afTimeStep);
		STOP_TIMING(Simulate)	
				
		////////////////////////////////////
		//Update the joints after simulation.
		for(tPhysicsJointListIt JointIt = mlstJoints.begin(); JointIt != mlstJoints.end(); )
		{
			iPhysicsJoint *pJoint = *JointIt;

			if(pJoint->OnPhysicsUpdate()==false)
			{
				++JointIt;
				continue;
			}
            
			if(pJoint->CheckBreakage())
			{
				JointIt = mlstJoints.erase(JointIt);
				hplDelete(pJoint);
			}
			else
			{
				++JointIt;
			}
		}
		////////////////////////////////////
		//Update the rigid bodies after simulation.
		START_TIMING(BodyAfterSimulate)	
		for(tPhysicsBodySetIt BodyIt = m_setUpdateBodies.begin(); BodyIt != m_setUpdateBodies.end(); ++BodyIt)
		{
			iPhysicsBody *pBody = *BodyIt;
			
			pBody->UpdateAfterSimulate(afTimeStep);
		}
		STOP_TIMING(BodyAfterSimulate)	

		////////////////////////////////////
		//Update Ropes after simulate
		for(tPhysicsRopeListIt it = mlstRopes.begin(); it != mlstRopes.end(); ++it)
		{
			iPhysicsRope *pRope = *it;

			pRope->UpdateAfterSimulate(afTimeStep);
		}

		// Use the final Newton poses, once per world tick (never per viewport).
		if(!mpFlex || afTimeStep <= 0) return;
		if(!mpFlex->Update(*this, afTimeStep, mpFlexFlows.get()))
		{
			Warning("FleX update failed, releasing the solver.\n");
			mpFlex.reset();
			mpFlexBindings.reset();
			return;
		}
		if(!mpFlexBindings || mFlexSettings.mfTimeScale == 0) return;
		for(auto& item : mpFlexBindings->instances)
		{
			auto& body = item.second;
			if(mpFlex->GetRigidTransform(body.handle, body.pose))
				body.ApplyPose(item.first, *mpFlex);
		}
	}

	bool iPhysicsWorld::SetFlexSettings(cFlexSettings settings)
	{
		if(!settings.IsValid()) return false;
		settings.mlMaxDiffuseParticles = cFlexSettings::RoundDiffuseCapacity(settings.mlMaxDiffuseParticles);
		if(IsFlexAllocationLocked() && !settings.HasSameAllocation(mFlexSettings))
			return false;
		if(mpFlex && mFlexSettings.mbDiffuseParticles && !settings.mbDiffuseParticles)
			mpFlex->ClearDiffuse();
		mFlexSettings = settings;
		return true;
	}

	bool iPhysicsWorld::EmitFlexFluid(const cVector3f& avCenter, const cVector3f& avVelocity, int alSide)
	{
		// Test the cube without overflowing even for a very large side.
		if(alSide <= 0 || alSide > mFlexSettings.mlMaxParticles / alSide / alSide) return false;
		for(int i = 0; i < 3; ++i)
			if(!std::isfinite(avCenter.v[i]) || !std::isfinite(avVelocity.v[i])) return false;
		if(!mpFlex) mpFlex = iFlexWorld::Create(mFlexSettings);
		return mpFlex && mpFlex->Emit(avCenter, avVelocity, alSide);
	}

	bool iPhysicsWorld::QueueFlexStream(const cMatrixf& nozzle, float speed)
	{
		if(!(speed > 0 && speed <= cFlexArea::MaxSpeed) || mFlexSettings.mfTimeScale == 0) return false;
		if(!mpFlex) mpFlex = iFlexWorld::Create(mFlexSettings);
		return mpFlex && mpFlex->QueueStream(nozzle, speed);
	}

	bool iPhysicsWorld::BeginFlexFluidGrab(const cVector3f& origin, const cVector3f& direction, float& distance)
	{
		return mpFlex && mFlexSettings.mfTimeScale > 0 && mpFlex->BeginFluidGrab(origin, direction, distance);
	}

	bool iPhysicsWorld::MoveFlexFluidGrab(const cVector3f& target)
	{
		return mpFlex && mFlexSettings.mfTimeScale > 0 && mpFlex->MoveFluidGrab(target);
	}

	void iPhysicsWorld::ReleaseFlexFluidGrab(const cVector3f& velocity)
	{
		if(mpFlex) mpFlex->ReleaseFluidGrab(velocity);
	}

	bool iPhysicsWorld::SetFlexArea(int id, const cFlexArea& area)
	{
		if(!area.IsValid()) return false;
		if(!mpFlexFlows) mpFlexFlows = std::make_unique<cFlexFlows>();
		auto& flow = mpFlexFlows->areas[id];
		if(flow.area.mBehavior != area.mBehavior) flow = cFlexFlows::cFlow{};
		// Create the solver during load, but only seed on the first running
		// step, once the other areas and all rigid bodies are registered.
		if(!mpFlex && ((area.mBehavior == eFlexFlowBehavior_Geometry && !flow.seeded) ||
			(area.mBehavior == eFlexFlowBehavior_Inflow && area.mfInitialVelocity > 0)))
		{
			mpFlex = iFlexWorld::Create(mFlexSettings);
			if(!mpFlex)
			{
				RemoveFlexArea(id);
				return false;
			}
		}
		flow.area = area;
		return true;
	}

	void iPhysicsWorld::RemoveFlexArea(int id)
	{
		if(!mpFlexFlows) return;
		mpFlexFlows->areas.erase(id);
		if(mpFlexFlows->areas.empty()) mpFlexFlows.reset();
	}

	void iPhysicsWorld::ClearFlexParticles()
	{
		if(!mpFlex) return;
		bool emitting = false;
		if(mpFlexFlows)
		{
			for(auto& entry : mpFlexFlows->areas)
			{
				auto& flow = entry.second;
				flow.seeded = true;
				flow.distance = 0;
				if(flow.area.mBehavior == eFlexFlowBehavior_Inflow && flow.area.mfInitialVelocity > 0)
					emitting = true;
			}
		}
		// Cached body samples still require the original spacing and capacity.
		// Keep an active inflow's solver warm unless applying a new allocation.
		auto* physics = !mpFlexBindings && mpWorld ? mpWorld->GetPhysics() : nullptr;
		const auto& requested = physics ? physics->GetFlexSettings(this) : mFlexSettings;
		if(mpFlex->HasRigids() || (emitting && mFlexSettings.HasSameAllocation(requested)))
		{
			mpFlex->ClearFluid();
			return;
		}

		mpFlex.reset();
		mFlexSettings.CopyAllocationFrom(requested);
		if(emitting) mpFlex = iFlexWorld::Create(mFlexSettings);
	}

	cMeshEntity* iPhysicsWorld::CreateFlexBody(const tString& name, cMesh* mesh, const cMatrixf& transform,
		const cVector3f& scale, const cFlexAsset& asset, tString& error)
	{
		if(!mpWorld)
		{
			error = "missing scene";
			return nullptr;
		}
		if(!mpFlexBindings) mpFlexBindings = std::make_unique<cFlexBindings>(mFlexSettings);
		auto& cache = mpFlexBindings->cache;
		const cFlexSoftMesh* soft = nullptr;
		if(asset.mbSoft)
		{
			soft = cache.GetSoft(mesh, scale, asset.mfExpansion, asset.mfClusterSpacing, asset.mfClusterRadius, error);
			if(!soft) return nullptr;
		}
		const auto* samples = soft ? &soft->particles : cache.Get(mesh, scale, asset.mfExpansion, error);
		if(!samples) return nullptr;
		if(!mpFlex) mpFlex = iFlexWorld::Create(mFlexSettings);
		if(!mpFlex)
		{
			error = "FleX solver unavailable";
			return nullptr;
		}
		const int handle = soft ? mpFlex->AddSoft(*soft, transform, asset.mfMass, asset.mfStiffness)
			: mpFlex->AddRigid(*samples, transform, asset.mfMass, asset.mfStiffness);
		if(!handle)
		{
			error = "cannot add body (check particle capacity and transform)";
			return nullptr;
		}
		cMeshEntity* entity = mpWorld->CreateMeshEntity(name, mesh, false);
		const cMatrixf scaling = cMath::MatrixScale(scale);
		entity->SetMatrix(cMath::MatrixMul(transform, scaling));
		std::unique_ptr<cFlexSkin> skin;
		if(soft)
		{
			skin = std::make_unique<cFlexSkin>();
			if(!skin->Bind(entity, scale, soft->centers, error))
			{
				mpFlex->RemoveRigid(handle);
				// The caller still owns its mesh reference on failure.
				mesh->IncUserCount();
				mpWorld->DestroyMeshEntity(entity);
				return nullptr;
			}
			Log("FleX: created soft body '%s' (%zu particles, %zu clusters, mesh cache size %zu).\n",
				name.c_str(), samples->size(), soft->centers.size(), cache.Size());
		}
		else
			Log("FleX: created rigid '%s' (%zu particles, mesh cache size %zu).\n",
				name.c_str(), samples->size(), cache.Size());
		mpFlexBindings->instances.emplace(entity, cFlexBindings::cInstance{
			handle, transform, transform, scaling, asset.mbGrabbable, std::move(skin)});
		return entity;
	}

	void iPhysicsWorld::DetachFlexRigid(cMeshEntity* entity)
	{
		if(!mpFlexBindings) return;
		auto& bodies = mpFlexBindings->instances;
		auto it = bodies.find(entity);
		if(it == bodies.end()) return;
		if(mpFlex) mpFlex->RemoveRigid(it->second.handle);
		bodies.erase(it);
	}

	int iPhysicsWorld::PickFlexRigid(const cVector3f& origin, const cVector3f& direction, float& distance) const
	{
		if(!mpFlexBindings || !(distance > 0)) return 0;
		int hit = 0;
		for(const auto& entry : mpFlexBindings->instances)
		{
			cMeshEntity* entity = entry.first;
			if(!entity->IsActive() || !entity->IsVisible()) continue;
			for(int i = 0; i < entity->GetSubMeshEntityNum(); ++i)
			{
				auto* sub = entity->GetSubMeshEntity(i);
				if(!sub->IsVisible() || sub->GetSubMesh()->IsCollideShape()) continue;
				const cVector3f end = origin + direction * distance;
				auto* bounds = sub->GetBoundingVolume();
				if(!cMath::CheckPointInAABBIntersection(origin, bounds->GetMin(), bounds->GetMax()) &&
					!cMath::CheckAABBLineIntersection(bounds->GetMin(), bounds->GetMax(), origin, end, nullptr, nullptr))
					continue;

				// Pick the visible surface, including thin details between samples.
				float t;
				if(cMath::CheckLineTriVertexBufferIntersection(origin, end, cMath::MatrixInverse(sub->GetWorldMatrix()),
					sub->GetVertexBuffer(), nullptr, &t, nullptr, false) && t < 1)
				{
					distance *= t;
					// A paused mesh still obscures interactable objects behind it.
					hit = entry.second.grabbable && mFlexSettings.mfTimeScale > 0 ? entry.second.handle : -1;
				}
			}
		}
		return hit;
	}

	bool iPhysicsWorld::GetFlexRigidMotion(int handle, cFlexRigidMotion& motion) const
	{
		return mpFlex && mpFlex->GetRigidMotion(handle, motion);
	}

	bool iPhysicsWorld::SetFlexRigidVelocity(int handle, const cVector3f& linear, const cVector3f& angular)
	{
		return mpFlex && mpFlex->SetRigidVelocity(handle, linear, angular);
	}

	bool iPhysicsWorld::SetHeldFlexRigid(int handle, iCharacterBody* player, const cVector3f* hit)
	{
		if(!mpFlex) return false;
		if(!handle) return mpFlex->SetHeldRigid(0, player);
		// Enforce the asset's opt-in even for callers that bypass picking.
		if(mpFlexBindings)
			for(const auto& entry : mpFlexBindings->instances)
				if(entry.second.handle == handle)
					return entry.second.grabbable && mpFlex->SetHeldRigid(handle, player, hit);
		return false;
	}

	std::map<int, cMatrixf> iPhysicsWorld::GetFlexRigidTransforms() const
	{
		std::map<int, cMatrixf> poses;
		if(mpFlexBindings)
			for(const auto& item : mpFlexBindings->instances)
				poses.emplace(item.first->GetUniqueID(), item.second.pose);
		return poses;
	}

	void iPhysicsWorld::RestoreFlexRigidTransforms(const std::map<int, cMatrixf>& poses)
	{
		if(!mpFlexBindings || !mpFlex) return;
		for(auto& item : mpFlexBindings->instances)
		{
			auto& body = item.second;
			auto saved = poses.find(item.first->GetUniqueID());
			const cMatrixf& pose = saved == poses.end() ? body.initial : saved->second;
			if(!mpFlex->ResetRigid(body.handle, pose))
			{
				Warning("FleX: could not restore '%s'.\n", item.first->GetName().c_str());
				continue;
			}
			body.pose = pose;
			body.ApplyPose(item.first, *mpFlex);
		}
	}

	cFlexParticleStats iPhysicsWorld::GetFlexParticleStats() const
	{
		if(mpFlex) return mpFlex->GetParticleStats();
		return {0, mFlexSettings.mlMaxParticles, 0, mFlexSettings.mlMaxDiffuseParticles};
	}

	const std::vector<cVector3f>& iPhysicsWorld::GetFlexParticles() const
	{
		static const std::vector<cVector3f> empty;
		return mpFlex ? mpFlex->GetParticles() : empty;
	}

	const std::vector<cFlexSurfaceParticle>& iPhysicsWorld::GetFlexSurfaceParticles() const
	{
		static const std::vector<cFlexSurfaceParticle> empty;
		return mpFlex && mFlexSettings.mbSurfaceRendering ? mpFlex->GetSurfaceParticles() : empty;
	}

	const std::vector<cFlexDiffuseParticle>& iPhysicsWorld::GetFlexDiffuseParticles() const
	{
		static const std::vector<cFlexDiffuseParticle> empty;
		return mpFlex && mFlexSettings.mbDiffuseParticles ? mpFlex->GetDiffuseParticles() : empty;
	}
	
	//-----------------------------------------------------------------------

	void iPhysicsWorld::DestroyShape(iCollideShape *apShape)
	{
		apShape->DecUserCount();
		if(apShape->HasUsers()==false)
		{
			STLFindAndDelete(mlstShapes, apShape);
		}
	}

	//-----------------------------------------------------------------------
	
	void iPhysicsWorld::DestroyBody(iPhysicsBody* apBody)
	{
		if(apBody->IsInUpdateList()) RemoveBodyFromUpdateList(apBody, true);
				
		tPhysicsBodyListIt it = mlstBodies.begin();
		for(; it != mlstBodies.end(); ++it)
		{
			iPhysicsBody *pBody = *it;
			if(pBody == apBody)
			{
				if(mpFlex) mpFlex->ForgetBody(pBody);
				pBody->Destroy();
				hplDelete(pBody);
				mlstBodies.erase(it);
				return;
			}
		}
	}

	iPhysicsBody *iPhysicsWorld::GetBody(const tString &asName)
	{
		return (iPhysicsBody*)STLFindByName(mlstBodies, asName);
	}

	cPhysicsBodyIterator iPhysicsWorld::GetBodyIterator()
	{
		return cPhysicsBodyIterator(&mlstBodies);
	}

	//-----------------------------------------------------------------------

	void iPhysicsWorld::EnableBodiesInBV(cBoundingVolume *apBV, bool abEnabled)
	{
		mvTempBodies.resize(0);
        GetBodiesInBV(apBV, &mvTempBodies);

		for(size_t i=0; i<mvTempBodies.size(); ++i)
		{
			iPhysicsBody *pBody = mvTempBodies[i];
			
			if(pBody->GetMass() > 0 && cMath::CheckBVIntersection(*apBV,*pBody->GetBoundingVolume()))
			{
				pBody->Enable();
			}
		}
	}

	//-----------------------------------------------------------------------

	void iPhysicsWorld::AddBodyToUpdateList(iPhysicsBody *apBody)
	{
		if(apBody->IsInUpdateList()) return;

		m_setUpdateBodies.insert(apBody);
		apBody->SetInUpdateList(true);
	}

	//NOTE: Skipping removing dynamic bodies for now since they will need to be checked if enabled 
	//		Still want to remove when destroying though.
	void iPhysicsWorld::RemoveBodyFromUpdateList(iPhysicsBody *apBody, bool abDestroyingBody)
	{
		if(apBody->IsInUpdateList()==false) return;

		m_setUpdateBodies.erase(apBody);
		apBody->SetInUpdateList(false);
	}

	//-----------------------------------------------------------------------

	void iPhysicsWorld::DestroyJoint(iPhysicsJoint* apJoint)
	{
		STLFindAndDelete(mlstJoints, apJoint);
	}

	iPhysicsJoint *iPhysicsWorld::GetJoint(const tString &asName)
	{
		return (iPhysicsJoint*)STLFindByName(mlstJoints, asName);
	}

	bool iPhysicsWorld::JointExists(iPhysicsJoint* apJoint)
	{
		tPhysicsJointListIt JointIt = mlstJoints.begin();
		for(; JointIt != mlstJoints.end(); ++JointIt)
		{
			if(*JointIt == apJoint) return true;
		}
		return false;
	}

	cPhysicsJointIterator iPhysicsWorld::GetJointIterator()
	{
		return cPhysicsJointIterator(&mlstJoints);
	}

	//-----------------------------------------------------------------------

	void iPhysicsWorld::DestroyCharacterBody(iCharacterBody* apBody)
	{
		STLFindAndDelete(mlstCharBodies, apBody);		
	}
		
	iPhysicsBody *iPhysicsWorld::GetCharacterBody(const tString &asName)
	{
		return (iPhysicsBody*)STLFindByName(mlstCharBodies, asName);
	}

	//-----------------------------------------------------------------------
	
	iPhysicsMaterial* iPhysicsWorld::GetMaterialFromName(const tString &asName)
	{
		tPhysicsMaterialMapIt it = m_mapMaterials.find(asName);
		if(it == m_mapMaterials.end()){
			return NULL;
		}

		iPhysicsMaterial *pMaterial =it->second;

        if(pMaterial->IsPreloaded()==false && pMaterial->GetSurfaceData())
		{
			pMaterial->SetPreloaded(true);
			pMaterial->GetSurfaceData()->PreloadData();
		}

		return pMaterial;
	}
	
	//-----------------------------------------------------------------------

	cPhysicsMaterialIterator iPhysicsWorld::GetMaterialIterator()
	{
		return cPhysicsMaterialIterator(&m_mapMaterials);
	}

	//-----------------------------------------------------------------------

	iPhysicsRope* iPhysicsWorld::GetRope(const tString &asName)
	{
		return (iPhysicsRope*) STLFindByName(mlstRopes, asName);
	}

	iPhysicsRope* iPhysicsWorld::GetRopeFromUniqueID(int alID)
	{
		for(tPhysicsRopeListIt it = mlstRopes.begin(); it != mlstRopes.end(); ++it)
		{
			iPhysicsRope* pRope = *it;
			
			if(pRope->GetUniqueID() == alID) return pRope;
		}
		return NULL;
	}

	void iPhysicsWorld::DestroyRope(iPhysicsRope* apRope)
	{
		STLFindAndDelete(mlstRopes, apRope);
	}

	//-----------------------------------------------------------------------
	
	void iPhysicsWorld::DestroyAll()
	{
		mpFlexFlows.reset();
		mpFlexBindings.reset();
		mpFlex.reset();
		STLDeleteAll(mlstCharBodies);
		
		//Bodies
		tPhysicsBodyListIt it = mlstBodies.begin();
		for(; it != mlstBodies.end(); ++it)
		{
			iPhysicsBody *pBody = *it;
		
			pBody->Destroy();
			hplDelete(pBody);
		}
		mlstBodies.clear();
		m_setUpdateBodies.clear();

		STLDeleteAll(mlstRopes);

		STLDeleteAll(mlstShapes);
		STLDeleteAll(mlstJoints);
		STLDeleteAll(mlstControllers);
		STLMapDeleteAll(m_mapMaterials);
	}

	//-----------------------------------------------------------------------

	
	void iPhysicsWorld::DestroyController(iPhysicsController *apController)
	{
		STLFindAndDelete(mlstControllers, apController);
	}

	//-----------------------------------------------------------------------

	void iPhysicsWorld::FadeoutAllLoopSounds(float afFadeSpeed)
	{
		////////////////////////////
		// Bodies
		tPhysicsBodyListIt bodyIt = mlstBodies.begin();
		for(; bodyIt != mlstBodies.end(); ++bodyIt)
		{
			iPhysicsBody *pBody = *bodyIt;

			cSoundEntity *pRollSound = pBody->GetRollSoundEntity();
			if(pRollSound && mpWorld->SoundEntityExists(pRollSound,pBody->GetRollSoundEntityID())) pRollSound->FadeOut(afFadeSpeed);
			pBody->SetRollSoundEntity(NULL);

			cSoundEntity *pScrapeSound = pBody->GetScrapeSoundEntity();
			if(pScrapeSound && mpWorld->SoundEntityExists(pScrapeSound, pBody->GetScrapeSoundEntityID())) pScrapeSound->FadeOut(afFadeSpeed);
			pBody->SetScrapeSoundEntity(NULL);
		}


		////////////////////////////
		// Joints
		tPhysicsJointListIt jointIt = mlstJoints.begin();
		for(; jointIt != mlstJoints.end(); ++jointIt)
		{
			iPhysicsJoint *pJoint = *jointIt;

			cSoundEntity *pLoopSound = pJoint->GetSound();
			if(pLoopSound && mpWorld->SoundEntityExists(pLoopSound, pJoint->GetSoundID())) pLoopSound->FadeOut(afFadeSpeed);
			pJoint->SetSound(NULL);
		}
	}

	//-----------------------------------------------------------------------


	void iPhysicsWorld::RenderContactPoints(iLowLevelGraphics *apLowLevel, const cColor& aPointColor,
											const cColor& aLineColor)
	{
		for(size_t i=0; i < mvContactPoints.size(); i++)
		{
			apLowLevel->DrawSphere(mvContactPoints[i].mvPoint,0.2f, aPointColor);
			apLowLevel->DrawLine(mvContactPoints[i].mvPoint, 
								mvContactPoints[i].mvNormal * mvContactPoints[i].mfDepth *0.2f,
								aLineColor);
			//Log("Rendering\n");
		}
	}
	
	//-----------------------------------------------------------------------
	
	bool iPhysicsWorld::CheckShapeWorldCollision(cVector3f *apPushVector,
							iCollideShape* apShape, const cMatrixf& a_mtxTransform,
							iPhysicsBody *apSkipBody, bool abSkipStatic, bool abIsCharacter,
							iPhysicsWorldCollisionCallback *apCallback,
							bool abCollideCharacter,
							int alMinPushStrength,
							tFlag alCollideFlags,
							bool abDebug)
	{
		cCollideData collideData;

		if(apPushVector) *apPushVector = cVector3f(0,0,0);
		bool bCollide = false;

		cBoundingVolume boundingVolume = apShape->GetBoundingVolume();
		boundingVolume.SetTransform(cMath::MatrixMul(a_mtxTransform, boundingVolume.GetTransform()));

		//Log("MAIN Position: %s Size: %s\n",boundingVolume.GetWorldCenter().ToString().c_str(),
		//	boundingVolume.GetSize().ToString().c_str());

		//if(abDebug)Log("--------------\n");

		int lBefore =0;
		int lAfter =0;
		
		mvTempBodies.resize(0);
		GetBodiesInBV(&boundingVolume, &mvTempBodies);
		
		for(size_t i=0; i<mvTempBodies.size(); ++i)
		{
			iPhysicsBody *pBody = mvTempBodies[i];
			
			if(pBody->IsActive()==false)continue;
			if(pBody->IsCharacter() && abCollideCharacter==false) continue;
			if(pBody == apSkipBody) continue;
			if(abSkipStatic && pBody->GetMass()==0 && pBody->IsCharacter()==false) continue;
			if(abIsCharacter && pBody->GetCollideCharacter()==false) continue;
			if(abIsCharacter==false && pBody->GetCollide()==false) continue;
			if(alMinPushStrength > pBody->GetPushStrength()) continue;
			if( (alCollideFlags & pBody->GetCollideFlags()) == 0)continue; 

			//Note: Still make this check, since GetBodiesInBV is not exact.
			if(cMath::CheckBVIntersection(boundingVolume,*pBody->GetBoundingVolume())==false)
			{
				continue;

			}
			
		   	collideData.SetMaxSize(32);
			bool bRet = CheckShapeCollision(apShape,a_mtxTransform, pBody->GetShape(),pBody->GetLocalMatrix(),
											collideData, 32, true);

			if(bRet && apPushVector)
			{
				//if(abDebug) Log(" Collided with '%s'\n",pBody->GetName().c_str());
					
				if(apCallback) apCallback->OnCollision(pBody, &collideData);

				for(int i=0; i< collideData.mlNumOfPoints; i++)
				{
					cCollidePoint &point = collideData.mvContactPoints[i];
				
					cVector3f vPush = point.mvNormal*point.mfDepth;

					if(std::abs(apPushVector->x) < std::abs(vPush.x)) apPushVector->x = vPush.x;
					if(std::abs(apPushVector->y) < std::abs(vPush.y)) apPushVector->y = vPush.y;
					if(std::abs(apPushVector->z) < std::abs(vPush.z)) apPushVector->z = vPush.z;
				}
			}
			if(bRet)bCollide = true;
		}
		//Log("--------------\n");
		
		return bCollide;
	}

	//-----------------------------------------------------------------------

}
