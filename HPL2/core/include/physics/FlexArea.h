// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "physics/PhysicsTypes.h"
#include <cstdint>

namespace hpl {

	enum eFlexFlowBehavior
	{
		eFlexFlowBehavior_Geometry,
		eFlexFlowBehavior_Inflow,
		eFlexFlowBehavior_Outflow
	};

	bool ParseFlexFlowBehavior(const tString& name, eFlexFlowBehavior& behavior);

	// Full dimensions in metres. The transform contains translation and rotation only.
	struct cFlexArea
	{
		static constexpr float MaxSpeed = 15.0f;
		eFlexFlowBehavior mBehavior = eFlexFlowBehavior_Geometry;
		cVector3f mvSize = cVector3f(1);
		cMatrixf mtxTransform = cMatrixf::Identity;
		float mfInitialVelocity = 0;

		bool IsValid() const;
		cVector3f GetVelocity() const;
	};

	// One lattice for the solver, viewport preview and save-time particle budget.
	// Inflow has a single layer on +Z. Outflow has no lattice.
	struct cFlexGrid
	{
		cFlexGrid(const cFlexArea& area, float spacing);
		uint64_t GetCount() const;
		double GetRate(float speed) const;
		cVector3f GetLocalPosition(int x, int y, int z) const;

		cVector3l mvCount = cVector3l(0);
		float mfSpacing;
	private:
		cVector3f mvOrigin = cVector3f(0);
	};
}
