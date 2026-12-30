// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "resources/Resources.h"

namespace hpl {

	// Shared with the Level Editor. Parsing and preview need no CUDA runtime.
	struct cFlexAsset
	{
		tString msMesh;
		float mfMass = 0;
		float mfStiffness = 1;
		float mfExpansion = 0;
		bool mbGrabbable = false;
		bool mbSoft = false;
		float mfClusterSpacing = 1.5f;
		float mfClusterRadius = 2.5f;

		bool Parse(cXmlElement* apRoot, tString& asError);
		bool Parse(cXmlElement* apRoot, tString& asError, float afSpacing);
	};

	class cEntityLoader_Flex : public iEntityLoader
	{
	public:
		explicit cEntityLoader_Flex(const tString& asType);
		iEntity3D* Load(const tString& asName, int alID, bool abActive, cXmlElement* apRoot,
			const cMatrixf& aTransform, const cVector3f& avScale, cWorld* apWorld,
			const tString& asFileName, const tWString& asFullPath, cResourceVarsObject*) override;
	};
}
