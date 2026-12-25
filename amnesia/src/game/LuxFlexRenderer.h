// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "LuxBase.h"

class cLuxFlexRenderer
{
public:
	explicit cLuxFlexRenderer(iLowLevelGraphics* apGfx);
	~cLuxFlexRenderer();

	void Draw(cRendererCallbackFunctions* apFunctions, const std::vector<cVector3f>& avParticles);

private:
	void CreateBuffer(iLowLevelGraphics* apGfx, int alCount);

	iGpuShader* mpVertex;
	iGpuShader* mpFragment;
	iGpuProgram* mpProgram = NULL;
	iVertexBuffer* mpBuffer = NULL;
	int mlRadius = -1;
};
