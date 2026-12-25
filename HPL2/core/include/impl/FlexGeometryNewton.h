// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef HPL_FLEX_GEOMETRY_NEWTON_H
#define HPL_FLEX_GEOMETRY_NEWTON_H

#include "math/MathTypes.h"
#include <vector>

namespace hpl {

	class iCollideShape;

	// One body-local collider. Multiply the body's pose by mtxOffset once.
	struct cFlexGeometry
	{
		enum eType { Box, Sphere, Capsule, Mesh };
		eType mType = Mesh;
		// Box half extents, or radius in x and capsule half segment in y.
		// Both Newton and FleX orient capsules along the local x axis.
		cVector3f mvSize;
		cMatrixf mtxOffset = cMatrixf::Identity;
		std::vector<cVector3f> mvVertices;
		std::vector<int> mvIndices;
	};

	// Appends each leaf of a Newton shape. Cache the result across pose updates.
	void ExtractFlexGeometry(iCollideShape* apShape, std::vector<cFlexGeometry>& avOut);

}

#endif
