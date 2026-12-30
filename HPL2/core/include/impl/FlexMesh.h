// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "math/MathTypes.h"
#include <map>
#include <tuple>

namespace hpl {

	class cMesh;

	// Cluster indices refer to the same, scaled rest particles in every instance.
	struct cFlexSoftMesh
	{
		std::vector<cVector3f> particles, centers;
		std::vector<std::vector<int>> clusters;
	};

	// Owned by one world. Samples include instance scale and mesh node
	// transforms, but retain the model's pivot and exclude the world pose.
	class cFlexMeshCache
	{
	public:
		cFlexMeshCache(int maxParticles, float spacing) : mlMaxParticles(maxParticles), mfSpacing(spacing) {}
		const std::vector<cVector3f>* Get(cMesh* mesh, const cVector3f& scale,
			float expansion, tString& error);
		const cFlexSoftMesh* GetSoft(cMesh* mesh, const cVector3f& scale, float expansion,
			float clusterSpacing, float clusterRadius, tString& error);
		size_t Size() const { return mSamples.size() + mSoftSamples.size(); }

	private:
		const int mlMaxParticles;
		const float mfSpacing;
		using tKey = std::tuple<tWString, cVector3f, float>;
		std::map<tKey, std::vector<cVector3f>> mSamples;
		std::map<std::tuple<tKey, float, float>, cFlexSoftMesh> mSoftSamples;
	};

}
