// SPDX-License-Identifier: GPL-3.0-or-later
#include "physics/FlexArea.h"

#include <limits>

namespace hpl {

	bool ParseFlexFlowBehavior(const tString& name, eFlexFlowBehavior& behavior)
	{
		if(name == "Geometry") behavior = eFlexFlowBehavior_Geometry;
		else if(name == "Inflow") behavior = eFlexFlowBehavior_Inflow;
		else if(name == "Outflow") behavior = eFlexFlowBehavior_Outflow;
		else return false;
		return true;
	}

	bool cFlexArea::IsValid() const
	{
		if(mBehavior < eFlexFlowBehavior_Geometry || mBehavior > eFlexFlowBehavior_Outflow) return false;
		for(float size : mvSize.v)
			if(!(size > 0) || !std::isfinite(size)) return false;
		for(float value : mtxTransform.v)
			if(!std::isfinite(value)) return false;
		return mBehavior == eFlexFlowBehavior_Outflow ||
			(mfInitialVelocity >= 0 && mfInitialVelocity <= MaxSpeed);
	}

	cVector3f cFlexArea::GetVelocity() const
	{
		// Transform local +Z as a direction, ignoring translation.
		const auto& m = mtxTransform.m;
		return cVector3f(m[0][2], m[1][2], m[2][2]) * mfInitialVelocity;
	}

	cFlexGrid::cFlexGrid(const cFlexArea& area, float spacing) : mfSpacing(spacing)
	{
		if(!area.IsValid() || area.mBehavior == eFlexFlowBehavior_Outflow ||
			!(spacing > 0) || !std::isfinite(spacing)) return;

		for(int i = 0; i < 3; ++i)
		{
			if(i == 2 && area.mBehavior == eFlexFlowBehavior_Inflow)
			{
				mvCount.z = 1;
				mvOrigin.z = area.mvSize.z * 0.5f;
				break;
			}
			// Allow for rounding at exact multiples of the rest distance.
			const double cells = double(area.mvSize.v[i]) / spacing;
			const double count = std::floor(cells + cells * std::numeric_limits<float>::epsilon());
			mvCount.v[i] = count >= INT_MAX ? INT_MAX : static_cast<int>(count);
			mvOrigin.v[i] = -0.5f * (mvCount.v[i] - 1) * spacing;
		}
	}

	uint64_t cFlexGrid::GetCount() const
	{
		if(!mvCount.x || !mvCount.y || !mvCount.z) return 0;
		const uint64_t layer = uint64_t(mvCount.x) * mvCount.y;
		const uint64_t limit = (std::numeric_limits<uint64_t>::max)();
		return layer > limit / mvCount.z ? limit : layer * mvCount.z;
	}

	double cFlexGrid::GetRate(float speed) const
	{
		return mfSpacing > 0 ? double(GetCount()) * speed / mfSpacing : 0;
	}

	cVector3f cFlexGrid::GetLocalPosition(int x, int y, int z) const
	{
		return mvOrigin + cVector3f(float(x),float(y),float(z)) * mfSpacing;
	}
}
