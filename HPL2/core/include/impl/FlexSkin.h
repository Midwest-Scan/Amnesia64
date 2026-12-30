// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "math/MathTypes.h"
#include <array>

namespace hpl {

	class cMeshEntity;
	class cSubMeshEntity;

	// One binding per placement. The submesh entities own the dynamic buffers.
	class cFlexSkin
	{
	public:
		bool Bind(cMeshEntity* entity, const cVector3f& scale, const std::vector<cVector3f>& centers, tString& error);
		void Update(const std::vector<cMatrixf>& poses, const cMatrixf& transform);

	private:
		struct cVertex
		{
			cVector3f position, normal, tangent;
			std::array<int, 4> indices;
			std::array<float, 4> weights;
		};
		struct cPart
		{
			cSubMeshEntity* sub;
			cMatrixf toLocal, normalToLocal;
			std::vector<cVertex> vertices;
		};
		std::vector<cVector3f> mvCenters;
		std::vector<cMatrixf> mvPalette;
		std::vector<cPart> mvParts;
	};
}
