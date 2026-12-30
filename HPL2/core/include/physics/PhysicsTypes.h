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

#ifndef HPL_PHYSICS_TYPES_H
#define HPL_PHYSICS_TYPES_H

#include "math/MathTypes.h"
#include <climits>
#include <cmath>

namespace hpl {

	//-----------------------------------------

	struct cFlexSettings
	{
		static constexpr int DefaultMaxParticles = 100000;
		static constexpr int MaxNeighborsPerParticle = 96;
		// Keep the neighbor index buffer's byte count within a signed 32-bit size.
		static constexpr int ParticleLimit = INT_MAX / (MaxNeighborsPerParticle * sizeof(int));

		// Limits for the in-game controls. Distances are metres, gravity is m/s^2.
		static constexpr float MinRadius = 0.02f, MaxRadius = 0.5f;
		static constexpr float MinRestDistanceRatio = 0.5f, MinCollisionDistanceRatio = 0.1f;
		static constexpr float MaxAdhesion = 1, MaxCohesion = 1, MaxViscosity = 100;
		static constexpr float MaxSurfaceTension = 1, MaxVorticityConfinement = 200;
		static constexpr float MaxGravity = 50, MinTimeScale = 0.01f, MaxTimeScale = 2;
		static constexpr int MaxIterations = 10, MaxSubsteps = 10;
		static constexpr int DiffuseParticleLimit = 1048576;
		// FleX 1.2 CUDA can corrupt saturated pools with a partial final block.
		// Use the same allocation in both backends so maps remain portable.
		static constexpr int DiffuseCapacityAlignment = 256;
		static constexpr int RoundDiffuseCapacity(int count)
		{
			if(count < 1 || count > DiffuseParticleLimit) return count;
			return ((count - 1) / DiffuseCapacityAlignment + 1) * DiffuseCapacityAlignment;
		}

		static constexpr float MaxDiffuseThreshold = 1000000, MaxDiffuseBuoyancy = 10, MaxDiffuseDrag = 10;
		static constexpr float MinDiffuseLifetime = 0.01f, MaxDiffuseLifetime = 30;
		static constexpr float MinDiffuseScale = 0.01f, MaxDiffuseScale = 2;

		int mlMaxParticles = DefaultMaxParticles;
		float mfRadius = 0.1f;
		float mfRestDistanceRatio = 0.65f;
		float mfCollisionDistanceRatio = 0.5f;
		float mfStaticFriction = 0;
		float mfDynamicFriction = 0.1f;
		bool mbAutoParticleFriction = true;
		float mfParticleFriction = 0.01f;
		float mfAdhesion = 0;
		float mfCohesion = 0.025f;
		float mfViscosity = 0.1f;
		float mfSurfaceTension = 0;
		float mfVorticityConfinement = 0;
		float mfGravity = -9.81f;
		float mfTimeScale = 1;
		int mlIterations = 4;
		int mlSubsteps = 3;
		bool mbPlayerCollision = true;
		bool mbSurfaceRendering = true;
		bool mbScreenSpaceReflections = true;
		bool mbCaustics = true;
		bool mbGGX = true;
		float mfSurfaceRoughness = 0.18f;
		float mfTurbidity = 0.0f; // Additional extinction per metre of water.
		cVector3f mvScatteringColor = cVector3f(0.35f, 0.32f, 0.24f);
		// These solver outputs only affect rendering. Zero disables each independently.
		float mfSmoothing = 1.0f;
		float mfAnisotropyScale = 1.25f;

		// Spray and foam use a separate particle pool.
		bool mbDiffuseParticles = true;
		int mlMaxDiffuseParticles = 16384;
		float mfDiffuseThreshold = 10000.0f;
		float mfDiffuseBuoyancy = 1.0f;
		float mfDiffuseDrag = 0.8f;
		int mlDiffuseBallistic = 4;
		float mfDiffuseLifetime = 2.0f;
		float mfDiffuseScale = 0.16f; // Radius in fluid rest distances.
		float mfDiffuseOpacity = 0.5f;

		float GetParticleFriction() const { return mbAutoParticleFriction ? 0.1f * mfDynamicFriction : mfParticleFriction; }
		float GetSpacing() const { return mfRadius * mfRestDistanceRatio; }
		float GetCollisionDistance() const { return GetSpacing() * mfCollisionDistanceRatio; }

		// Changing either pool's capacity or the sampling scale requires a new solver.
		bool HasSameAllocation(const cFlexSettings& other) const
		{
			return mlMaxParticles == other.mlMaxParticles && mlMaxDiffuseParticles == other.mlMaxDiffuseParticles &&
				mfRadius == other.mfRadius &&
				mfRestDistanceRatio == other.mfRestDistanceRatio && mfCollisionDistanceRatio == other.mfCollisionDistanceRatio;
		}

		bool operator==(const cFlexSettings& other) const
		{
			return HasSameAllocation(other) &&
				mfStaticFriction == other.mfStaticFriction && mfDynamicFriction == other.mfDynamicFriction &&
				mbAutoParticleFriction == other.mbAutoParticleFriction && (mbAutoParticleFriction || mfParticleFriction == other.mfParticleFriction) &&
				mfAdhesion == other.mfAdhesion && mfCohesion == other.mfCohesion && mfViscosity == other.mfViscosity &&
				mfSurfaceTension == other.mfSurfaceTension && mfVorticityConfinement == other.mfVorticityConfinement &&
				mfGravity == other.mfGravity && mfTimeScale == other.mfTimeScale &&
				mlIterations == other.mlIterations && mlSubsteps == other.mlSubsteps && mbPlayerCollision == other.mbPlayerCollision &&
				mbSurfaceRendering == other.mbSurfaceRendering && mbScreenSpaceReflections == other.mbScreenSpaceReflections &&
				mbCaustics == other.mbCaustics && mbGGX == other.mbGGX && mfSurfaceRoughness == other.mfSurfaceRoughness &&
				mfTurbidity == other.mfTurbidity && mvScatteringColor == other.mvScatteringColor &&
				mfSmoothing == other.mfSmoothing && mfAnisotropyScale == other.mfAnisotropyScale &&
				mbDiffuseParticles == other.mbDiffuseParticles && mfDiffuseThreshold == other.mfDiffuseThreshold &&
				mfDiffuseBuoyancy == other.mfDiffuseBuoyancy && mfDiffuseDrag == other.mfDiffuseDrag &&
				mlDiffuseBallistic == other.mlDiffuseBallistic && mfDiffuseLifetime == other.mfDiffuseLifetime &&
				mfDiffuseScale == other.mfDiffuseScale && mfDiffuseOpacity == other.mfDiffuseOpacity;
		}

		void CopyAllocationFrom(const cFlexSettings& other)
		{
			mlMaxParticles = other.mlMaxParticles;
			mlMaxDiffuseParticles = other.mlMaxDiffuseParticles;
			mfRadius = other.mfRadius;
			mfRestDistanceRatio = other.mfRestDistanceRatio;
			mfCollisionDistanceRatio = other.mfCollisionDistanceRatio;
		}

		static bool IsValidTimeScale(float scale)
		{
			return scale == 0 || (scale >= MinTimeScale && scale <= MaxTimeScale);
		}

		static bool IsValidScatteringColor(const cVector3f& color)
		{
			for(float channel : color.v)
				if(!(channel >= 0 && channel <= 1)) return false;
			return true;
		}

		bool IsValid() const
		{
			return mlMaxParticles >= 1 && mlMaxParticles <= ParticleLimit &&
				mfRadius >= MinRadius && mfRadius <= MaxRadius &&
				mfRestDistanceRatio >= MinRestDistanceRatio && mfRestDistanceRatio <= 1 &&
				mfCollisionDistanceRatio >= MinCollisionDistanceRatio && mfCollisionDistanceRatio <= 1 &&
				mfAdhesion >= 0 && mfAdhesion <= MaxAdhesion &&
				mfCohesion >= 0 && mfCohesion <= MaxCohesion &&
				mfViscosity >= 0 && mfViscosity <= MaxViscosity &&
				mfSurfaceTension >= 0 && mfSurfaceTension <= MaxSurfaceTension &&
				mfVorticityConfinement >= 0 && mfVorticityConfinement <= MaxVorticityConfinement &&
				mfGravity >= -MaxGravity && mfGravity <= MaxGravity && IsValidTimeScale(mfTimeScale) &&
				mlIterations >= 1 && mlIterations <= MaxIterations &&
				mlSubsteps >= 1 && mlSubsteps <= MaxSubsteps &&
				std::isfinite(mfParticleFriction) && mfParticleFriction >= 0 &&
				std::isfinite(mfStaticFriction) && mfStaticFriction >= 0 &&
				std::isfinite(mfDynamicFriction) && mfDynamicFriction >= 0 &&
				mfSurfaceRoughness >= 0 && mfSurfaceRoughness <= 1 &&
				std::isfinite(mfTurbidity) && mfTurbidity >= 0 &&
				IsValidScatteringColor(mvScatteringColor) &&
				mfSmoothing >= 0 && mfSmoothing <= 1 &&
				std::isfinite(mfAnisotropyScale) && mfAnisotropyScale >= 0 &&
				mlMaxDiffuseParticles >= 1 && mlMaxDiffuseParticles <= DiffuseParticleLimit &&
				mfDiffuseThreshold >= 0 && mfDiffuseThreshold <= MaxDiffuseThreshold &&
				mfDiffuseBuoyancy >= 0 && mfDiffuseBuoyancy <= MaxDiffuseBuoyancy &&
				mfDiffuseDrag >= 0 && mfDiffuseDrag <= MaxDiffuseDrag &&
				mlDiffuseBallistic >= 0 && mlDiffuseBallistic <= MaxNeighborsPerParticle &&
				mfDiffuseLifetime >= MinDiffuseLifetime && mfDiffuseLifetime <= MaxDiffuseLifetime &&
				mfDiffuseScale >= MinDiffuseScale && mfDiffuseScale <= MaxDiffuseScale &&
				mfDiffuseOpacity >= 0 && mfDiffuseOpacity <= 1;
		}
	};

	enum eCollideShapeType
	{
		eCollideShapeType_Null,
		eCollideShapeType_Box,
		eCollideShapeType_Sphere,
		eCollideShapeType_Cylinder,
		eCollideShapeType_Capsule,
		eCollideShapeType_ConvexHull,
		eCollideShapeType_Mesh,
		eCollideShapeType_Compound,
		eCollideShapeType_StaticScene,
		eCollideShapeType_LastEnum
	};

	//-----------------------------------------

	enum ePhysicsAccuracy
	{
		ePhysicsAccuracy_Low,
		ePhysicsAccuracy_Medium,
		ePhysicsAccuracy_High,
		ePhysicsAccuracy_LastEnum
	};

	//----------------------------------------------------

	enum eVelocityAxes
	{
		eVelocityAxes_XZ,
		eVelocityAxes_Y,
		eVelocityAxes_XYZ,
		eVelocityAxes_LastEnum
	};

	//----------------------------------------------------

	typedef tFlag tPhysicsConnectionFlag;
	
	#define ePhysicsConnectionFlag_DependOnBodyRotation		(0x00000001)
	#define ePhysicsConnectionFlag_AlignBodyCenter			(0x00000002)
	#define ePhysicsConnectionFlag_AlignBodyRotation		(0x00000004)
	#define ePhysicsConnectionFlag_DisableBodyGravity		(0x00000008)
	#define ePhysicsConnectionFlag_AffectChar				(0x00000010)
	#define ePhysicsConnectionFlag_AlignCharRotation		(0x00000020)
	#define ePhysicsConnectionFlag_DependOnCharRotation		(0x00000040)
	#define ePhysicsConnectionFlag_AllowCollision			(0x00000080)

	//----------------------------------------------------

	class iVerletParticleContainer;

	typedef std::list<iVerletParticleContainer*> tVerletParticleContainerList;
	typedef tVerletParticleContainerList::iterator tVerletParticleContainerListIt;


	//----------------------------------------------------

	class cPhysicsRayParams
	{
	public:
		float mfT;
		float mfDist;
		cVector3f mvNormal;
		cVector3f mvPoint;
	};

	//----------------------------------------------------
	
	class iPhysicsBody;

	class iPhysicsRayCallback
	{
	public:
		virtual bool BeforeIntersect(iPhysicsBody *pBody){return true;}
		virtual bool OnIntersect(iPhysicsBody *pBody,cPhysicsRayParams *apParams)=0;
	};

	//----------------------------------------------------

	class cCollideData;

	class iPhysicsWorldCollisionCallback
	{
	public:
		virtual void OnCollision(iPhysicsBody *apBody, cCollideData *apCollideData)=0;
	};


	//----------------------------------------------------
}

#endif // HPL_PHYSICS_TYPES_H
