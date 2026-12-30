// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "LuxBase.h"

class cLuxFlexRenderer
{
public:
	explicit cLuxFlexRenderer(iLowLevelGraphics* apGfx);
	~cLuxFlexRenderer();

	bool ReserveParticles(int alCapacity, bool abAxes);
	bool ReserveDiffuse(int alCapacity);
	void Draw(cRendererCallbackFunctions* apFunctions, iPhysicsWorld* apWorld);

private:
	// Embedded shaders bypass the resource manager. Each program owns its pair.
	struct cProgram
	{
		~cProgram();
		bool Create(iLowLevelGraphics* apGfx, const char* asName, const char* asVertex, const char* asFragment);
		iGpuShader* mpVertex = NULL;
		iGpuShader* mpFragment = NULL;
		iGpuProgram* mpProgram = NULL;
	};

	struct cTargets;
	struct cCaustics;
	bool PrepareSurface(cRendererCallbackFunctions* apFunctions);
	bool PrepareCaustics(cRendererCallbackFunctions* apFunctions);
	void DrawCaustics(cRendererCallbackFunctions* apFunctions, cLightSpot* apLight, float afZoom, const cFlexSettings& aSettings,
		iFrameBuffer* apScene, const cVector2f& avOrigin);
	void FilterDepth(cRendererCallbackFunctions* apFunctions, iFrameBuffer** apBuffers,
		iTexture** apTextures, const cVector2f& avPixel, float afSampleScale, bool abLight);
	void DrawSurface(cRendererCallbackFunctions* apFunctions, const cFlexSettings& aSettings, cLightSpot* apLight, float afZoom);
	void DrawDiffuse(cRendererCallbackFunctions* apFunctions, iPhysicsWorld* apWorld, bool abSurface);

	iLowLevelGraphics* mpGfx;
	cProgram mSpheres, mEllipsoids, mFilter, mComposite, mDiffuse;
	cTargets* mpTargets = NULL;
	cCaustics* mpCaustics = NULL;
	bool mbCausticsFailed = false;
	iVertexBuffer* mpBuffer = NULL;
	iVertexBuffer* mpDiffuseBuffer = NULL;
	bool mbDiffuseFailed = false;
	bool mbHasAxes = false;
	bool mbSurfaceFailed = false;
};
