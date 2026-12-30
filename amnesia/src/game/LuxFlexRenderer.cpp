// SPDX-License-Identifier: GPL-3.0-or-later

#include "LuxFlexRenderer.h"
#include "LuxFlexShaders.h"
#include "LuxFlexCaustics.h"
#include "graphics/RendererDeferred.h"
#include "scene/LightSpot.h"
#include "graphics/FrameBuffer.h"
#include "graphics/RenderList.h"
#include "math/BoundingVolume.h"
#include "math/Frustum.h"
#include "scene/Light.h"
#include "scene/LightBox.h"
#include <algorithm>

using namespace LuxFlexShaders;

cLuxFlexRenderer::cProgram::~cProgram()
{
	if(mpProgram) hplDelete(mpProgram);
	if(mpVertex) hplDelete(mpVertex);
	if(mpFragment) hplDelete(mpFragment);
}

bool cLuxFlexRenderer::cProgram::Create(iLowLevelGraphics* apGfx, const char* asName,
	const char* asVertex, const char* asFragment)
{
	mpVertex = apGfx->CreateGpuShader(tString(asName) + "VS", eGpuShaderType_Vertex);
	mpFragment = apGfx->CreateGpuShader(tString(asName) + "FS", eGpuShaderType_Fragment);
	if(!mpVertex || !mpFragment || !mpVertex->CreateFromString(asVertex) || !mpFragment->CreateFromString(asFragment))
		return false;

	mpProgram = apGfx->CreateGpuProgram(asName);
	if(!mpProgram) return false;
	mpProgram->SetAutoDestroyShaders(false);
	mpProgram->SetShader(eGpuShaderType_Vertex, mpVertex);
	mpProgram->SetShader(eGpuShaderType_Fragment, mpFragment);
	if(mpProgram->Link()) return true;
	hplDelete(mpProgram);
	mpProgram = NULL;
	return false;
}

// Private render targets. Never sample the active scene color or share its
// depth attachment while reconstructing the surface.
struct cLuxFlexRenderer::cTargets
{
	enum { Depth, Temporary, Thickness, Scene, OpaqueDepth, Count };
	cVector2l mvSize;
	iTexture* mpTexture[Count] = {};
	iFrameBuffer* mpBuffer[3] = {};
	iDepthStencilBuffer* mpDepth = NULL;

	~cTargets()
	{
		for(auto* p : mpBuffer) if(p) hplDelete(p);
		if(mpDepth) hplDelete(mpDepth);
		for(auto* p : mpTexture) if(p) hplDelete(p);
	}

	bool Create(iLowLevelGraphics* apGfx, const cVector2l& avSize)
	{
		mvSize = avSize;
		mpDepth = apGfx->CreateDepthStencilBuffer(avSize,24,0);
		if(!mpDepth) return false;

		const char* names[] = { "FlexDepth", "FlexTemp", "FlexThickness", "FlexScene", "FlexOpaqueDepth" };
		const ePixelFormat formats[] = { ePixelFormat_Luminance32, ePixelFormat_Luminance32,
			ePixelFormat_Luminance16, ePixelFormat_RGBA, ePixelFormat_Depth24 };
		for(int i = 0; i < Count; ++i)
		{
			iTexture* texture = mpTexture[i] = apGfx->CreateTexture(names[i],eTextureType_2D,eTextureUsage_RenderTarget);
			if(!texture || !texture->CreateFromRawData(cVector3l(avSize.x,avSize.y,1),formats[i],NULL))
				return false;
			texture->SetWrapSTR(eTextureWrap_ClampToEdge);
			texture->SetFilter(i == OpaqueDepth ? eTextureFilter_Nearest : eTextureFilter_Bilinear);
			if(i >= Scene) continue;

			iFrameBuffer* buffer = mpBuffer[i] = apGfx->CreateFrameBuffer(names[i]);
			if(!buffer) return false;
			buffer->SetTexture2D(0,texture);
			if(i == Depth) buffer->SetDepthStencilBuffer(mpDepth);
			if(!buffer->CompileAndValidate()) return false;
		}
		return true;
	}
};

// Optional resources are independent from camera reconstruction. In
// particular, a driver without vertex texture fetch can still draw water.
struct cLuxFlexRenderer::cCaustics
{
	enum { Depth, Temporary, Paths, Flux, Lit, Count };
	enum { LightSize = 512, GridSize = 384 };
	cProgram mTrace, mWave, mReceiver, mBlit;
	iTexture* mpTexture[Count] = {};
	iFrameBuffer* mpBuffer[Count] = {};
	iDepthStencilBuffer* mpDepth = NULL;
	iVertexBuffer* mpGrid = NULL;

	const iPhysicsWorld* mpZoomWorld = NULL;
	const cLightSpot* mpZoomLight = NULL;
	unsigned int mlZoomFrame = 0;
	float mfZoom = 1, mfTargetZoom = 1;
	double mfTargetSince = 0;

	float UpdateZoom(const iPhysicsWorld* world, const cLightSpot* spot, float coverage)
	{
		// A clear, a skipped pass or a different spotlight starts a new crop.
		const unsigned int frame = iRenderer::GetRenderFrameCount();
		const bool reset = world != mpZoomWorld || spot != mpZoomLight || frame - mlZoomFrame > 1;
		mpZoomWorld = world;
		mpZoomLight = spot;
		mlZoomFrame = frame;

		// Keep the current crop until the water reaches 98% of its extent.
		// A tighter crop needs 10% headroom and a sustained fit.
		float target = 1;
		while(target < 8)
		{
			const float limit = reset || target < mfZoom ? 0.98f : 0.90f;
			if(coverage * (target * 2) >= limit) break;
			target *= 2;
		}

		const double now = gpBase->mpEngine->GetGameTime();
		if(reset || target != mfTargetZoom)
		{
			mfTargetZoom = target;
			mfTargetSince = now;
		}
		if(reset || target < mfZoom || now - mfTargetSince >= 0.2)
			mfZoom = target;
		return mfZoom;
	}

	~cCaustics()
	{
		if(mpGrid) hplDelete(mpGrid);
		for(auto* p : mpBuffer) if(p) hplDelete(p);
		if(mpDepth) hplDelete(mpDepth);
		for(auto* p : mpTexture) if(p) hplDelete(p);
	}

	bool Create(iLowLevelGraphics* gfx, const cVector2l& size)
	{
		if(gfx->GetCaps(eGraphicCaps_MaxTextureImageUnits) < 8 ||
		   !mTrace.Create(gfx,"FlexTrace",ScreenVS,TraceFS) ||
		   !mWave.Create(gfx,"FlexWavefront",WavefrontVS,WavefrontFS) ||
		   !mReceiver.Create(gfx,"FlexReceiver",ScreenVS,ReceiverFS) ||
		   !mBlit.Create(gfx,"FlexResolve",ScreenVS,BlitFS)) return false;

		if(!mTrace.mpProgram->SetSamplerToUnit("opaqueDepth",1) ||
		   !mTrace.mpProgram->SetSamplerToUnit("water",2) ||
		   !mTrace.mpProgram->SetSamplerToUnit("shadow",7) ||
		   !mWave.mpProgram->SetSamplerToUnit("opaqueDepth",1) ||
		   !mWave.mpProgram->SetSamplerToUnit("paths",2) ||
		   !mWave.mpProgram->SetSamplerToUnit("water",3) ||
		   !mBlit.mpProgram->SetSamplerToUnit("litScene",0)) return false;
		const char* samplers[] = {"albedo","opaqueDepth","energy","normals","radial","angular","gobo","shadow"};
		for(int i = 0; i < 8; ++i)
			if(!mReceiver.mpProgram->SetSamplerToUnit(samplers[i],i)) return false;

		mpDepth = gfx->CreateDepthStencilBuffer(cVector2l(LightSize),24,0);
		if(!mpDepth) return false;
		const char* names[] = {"FlexLightDepth","FlexLightTemp","FlexPaths","FlexFlux","FlexLitScene"};
		const ePixelFormat formats[] = {ePixelFormat_Luminance32,ePixelFormat_Luminance32,
			ePixelFormat_RGBA32,ePixelFormat_Luminance16,ePixelFormat_RGBA16};
		for(int i = 0; i < Count; ++i)
		{
			cVector2l dims = i < Paths ? cVector2l(LightSize) : size;
			if(i == Paths) dims = cVector2l(GridSize);
			auto* texture = mpTexture[i] = gfx->CreateTexture(names[i],eTextureType_2D,eTextureUsage_RenderTarget);
			if(!texture || !texture->CreateFromRawData(cVector3l(dims.x,dims.y,1),formats[i],NULL)) return false;
			texture->SetWrapSTR(eTextureWrap_ClampToEdge);
			texture->SetFilter(i == Paths ? eTextureFilter_Nearest : eTextureFilter_Bilinear);
			auto* buffer = mpBuffer[i] = gfx->CreateFrameBuffer(names[i]);
			if(!buffer) return false;
			buffer->SetTexture2D(0,texture);
			if(i == Depth) buffer->SetDepthStencilBuffer(mpDepth);
			if(!buffer->CompileAndValidate()) return false;
		}

		// This grid stores ray coordinates only. Moving water never requires
		// rebuilding the mesh or reordering the solver's particle stream.
		const int n = GridSize-1;
		mpGrid = gfx->CreateVertexBuffer(eVertexBufferType_Hardware,eVertexBufferDrawType_Tri,
			eVertexBufferUsageType_Static,(n+1)*(n+1),6*n*n);
		if(!mpGrid) return false;
		mpGrid->CreateElementArray(eVertexBufferElement_Position,eVertexBufferElementFormat_Float,3);
		for(int y = 0; y <= n; ++y)
		for(int x = 0; x <= n; ++x)
		{
			mpGrid->AddVertexVec3f(eVertexBufferElement_Position,cVector3f((x+0.5f)/GridSize,(y+0.5f)/GridSize,0));
			if(x == n || y == n) continue;
			int a = y*(n+1) + x, b = a + n+1;
			for(int i : {a,a+1,b+1,b+1,b,a}) mpGrid->AddIndex(i);
		}
		return mpGrid->Compile(0);
	}
};

bool cLuxFlexRenderer::PrepareCaustics(cRendererCallbackFunctions* f)
{
	if(mpCaustics) return true;
	iFrameBuffer* scene = mpGfx->GetCurrentFrameBuffer();
	mpCaustics = hplNew(cCaustics, ());
	mpGfx->SetActiveTextureUnit(0);
	bool ok = mpCaustics->Create(mpGfx,mpTargets->mvSize);
	f->SetFrameBuffer(scene,true);
	if(!ok)
	{
		hplDelete(mpCaustics);
		mpCaustics = NULL;
		mbCausticsFailed = true;
		Warning("FleX caustics initialization failed. Continuing with the liquid surface.\n");
	}
	return ok;
}

// Bound the cost to one visible spotlight overlapping the fluid. Skip
// shadowed lights if the deferred renderer already recycled their slot.
static cLightSpot* SelectSpot(cRendererCallbackFunctions* f, const cVector3f& lo, const cVector3f& hi)
{
	cRenderList* list = f->GetSettings()->mpRenderList;
	cLightSpot* best = NULL;
	float score = 0;
	const cVector3f center = (lo + hi) * 0.5f;
	cBoundingVolume bounds;
	bounds.SetLocalMinMax(lo,hi);
	for(int i = 0; list && i < list->GetLightNum(); ++i)
	{
		iLight* light = list->GetLight(i);
		if(light->GetLightType() != eLightType_Spot || light->GetRadius() <= 0) continue;
		auto* spot = static_cast<cLightSpot*>(light);
		if(!spot->GetFalloffMap() || (!spot->GetGoboTexture() && !spot->GetSpotFalloffMap()) ||
			spot->GetCosHalfFOV() >= 1 || !spot->CollidesWithBV(&bounds)) continue;
		if(spot->GetCastShadows() && f->GetSettings()->mbRenderShadows && !f->GetCurrentShadowMap(spot)) continue;
		const cColor& c = spot->GetDiffuseColor();
		float d = cMath::Vector3Dist(spot->GetWorldPosition(),center) / spot->GetRadius();
		float weight = (c.r + c.g + c.b) / (1 + d*d);
		if(weight > score)
		{
			best = spot;
			score = weight;
		}
	}
	return best;
}

// Filter widths were tuned for the default grid. Keep their footprint in
// particle spacings as the simulation resolution changes.
static float FlexSampleScale(const cFlexSettings& settings)
{
	return settings.GetSpacing() / cFlexSettings().GetSpacing();
}

// Project each particle at its own depth. The corners of the world bounds
// would combine a splash's height with the farthest edge of the pool.
static float SpotCoverage(cLightSpot* spot, const std::vector<cFlexSurfaceParticle>& particles, float particleRadius)
{
	const cMatrixf& view = spot->GetViewMatrix();
	const cMatrixf& projection = spot->GetProjectionMatrix();
	const float nearClip = spot->GetNearClipPlane();
	float radius = 0;
	for(const auto& particle : particles)
	{
		const cVector3f p = cMath::MatrixMul(view,particle.mvPosition);
		if(-p.z + particleRadius <= nearClip) continue;
		const float depth = -p.z - particleRadius;
		if(depth <= nearClip) return 1;
		const float u = (cMath::Abs(p.x) + particleRadius) * projection.m[0][0];
		const float v = (cMath::Abs(p.y) + particleRadius) * projection.m[1][1];
		radius = cMath::Max(radius,cMath::Max(u,v) / depth);
		if(radius >= 0.5f) break; // Even a 2x crop would clip the water.
	}
	return radius;
}

cLuxFlexRenderer::cLuxFlexRenderer(iLowLevelGraphics* apGfx) : mpGfx(apGfx)
{
	if(!mSpheres.Create(mpGfx,"FlexSphere",SphereVS,SphereFS))
		Warning("FleX particle debug shader is unavailable.\n");
}

cLuxFlexRenderer::~cLuxFlexRenderer()
{
	if(mpCaustics) hplDelete(mpCaustics);
	if(mpTargets) hplDelete(mpTargets);
	if(mpBuffer) hplDelete(mpBuffer);
	if(mpDiffuseBuffer) hplDelete(mpDiffuseBuffer);
}

bool cLuxFlexRenderer::PrepareSurface(cRendererCallbackFunctions* f)
{
	if(!mComposite.mpProgram)
	{
		if(!mpGfx->GetCaps(eGraphicCaps_RenderToTexture) || !mpGfx->GetCaps(eGraphicCaps_TextureFloat) ||
			mpGfx->GetCaps(eGraphicCaps_MaxTextureImageUnits) < 4 || mpGfx->GetCaps(eGraphicCaps_MaxTextureCoordUnits) < 4)
			return false;

		if(!mEllipsoids.Create(mpGfx,"FlexEllipsoid",EllipsoidVS,EllipsoidFS) ||
			!mFilter.Create(mpGfx,"FlexFilter",ScreenVS,FilterFS) ||
			!mComposite.Create(mpGfx,"FlexComposite",ScreenVS,CompositeFS)) return false;

		if(!mEllipsoids.mpProgram->SetSamplerToUnit("opaqueDepth",1) ||
			!mFilter.mpProgram->SetSamplerToUnit("surface",2) ||
			!mComposite.mpProgram->SetSamplerToUnit("scene",0) ||
			!mComposite.mpProgram->SetSamplerToUnit("opaqueDepth",1) ||
			!mComposite.mpProgram->SetSamplerToUnit("surface",2) ||
			!mComposite.mpProgram->SetSamplerToUnit("thickness",3)) return false;
	}

	const cVector2l size = f->GetRenderTargetSize();
	if(mpTargets && mpTargets->mvSize == size) return true;

	// HPL unbinds the framebuffer when validating attachments. Restore
	// the actual scene target and viewport even on allocation failure.
	iFrameBuffer* scene = mpGfx->GetCurrentFrameBuffer();
	if(mpCaustics) hplDelete(mpCaustics);
	mpCaustics = NULL;
	if(mpTargets) hplDelete(mpTargets);
	mpTargets = hplNew(cTargets, ());
	mpGfx->SetActiveTextureUnit(0);
	bool ok = mpTargets->Create(mpGfx,size);
	f->SetFrameBuffer(scene,true);
	if(!ok)
	{
		hplDelete(mpTargets);
		mpTargets = NULL;
	}
	return ok;
}

static void WriteQuad(float*& data, const cVector3f& v)
{
	for(int j = 0; j < 4; ++j)
	{
		*data++ = v.x;
		*data++ = v.y;
		*data++ = v.z;
	}
}

void cLuxFlexRenderer::Draw(cRendererCallbackFunctions* f, iPhysicsWorld* world)
{
	const auto& raw = world->GetFlexParticles();
	if(raw.empty()) return;
	const int count = static_cast<int>(raw.size());
	const cFlexSettings& settings = world->GetFlexSettings();
	bool surface = settings.mbSurfaceRendering && !mbSurfaceFailed &&
		f->GetFrustum()->GetProjectionType() == eProjectionType_Perspective;

	f->SetProgram(NULL);
	f->SetVertexBuffer(NULL);
	f->SetTextureRange(NULL,0);
	// A solver can also be created by the first emission after the map has loaded.
	if(surface && (!PrepareSurface(f) || !ReserveParticles(settings.mlMaxParticles,true)))
	{
		Warning("FleX liquid surface initialization failed. Using debug spheres.\n");
		mbSurfaceFailed = true;
		surface = false;
	}

	cLightSpot* spot = NULL;
	float zoom = 1;
	if(surface)
	{
		const auto& particles = world->GetFlexSurfaceParticles();
		surface = particles.size() == raw.size();
		if(surface)
		{
			float* center = mpBuffer->GetFloatArray(eVertexBufferElement_Position);
			float* x = mpBuffer->GetFloatArray(eVertexBufferElement_Texture1);
			float* y = mpBuffer->GetFloatArray(eVertexBufferElement_Texture2);
			float* z = mpBuffer->GetFloatArray(eVertexBufferElement_Texture3);
			const bool caustics = settings.mbCaustics && !mbCausticsFailed;
			cVector3f lo = particles.front().mvPosition, hi = lo;
			for(const auto& particle : particles)
			{
				if(caustics)
				{
					lo = cMath::Vector3Min(lo,particle.mvPosition);
					hi = cMath::Vector3Max(hi,particle.mvPosition);
				}
				WriteQuad(center,particle.mvPosition);
				WriteQuad(x,particle.mvAxes[0]);
				WriteQuad(y,particle.mvAxes[1]);
				WriteQuad(z,particle.mvAxes[2]);
			}
			if(caustics)
			{
				const cVector3f padding(settings.mfRadius);
				spot = SelectSpot(f,lo-padding,hi+padding);
				if(spot && !PrepareCaustics(f)) spot = NULL;
				if(spot) zoom = mpCaustics->UpdateZoom(world,spot,SpotCoverage(spot,particles,settings.mfRadius));
			}
			mpBuffer->UpdateVertexPrefix(eVertexElementFlag_Position | eVertexElementFlag_Texture1 |
				eVertexElementFlag_Texture2 | eVertexElementFlag_Texture3,count * 4);
		}
	}
	if(!surface)
	{
		if(!mSpheres.mpProgram || !ReserveParticles(settings.mlMaxParticles,false)) return;
		float* center = mpBuffer->GetFloatArray(eVertexBufferElement_Position);
		for(const auto& v : raw) WriteQuad(center,v);
		mpBuffer->UpdateVertexPrefix(eVertexElementFlag_Position,count * 4);
	}
	mpBuffer->SetElementNum(count * 6);

	f->SetNormalFrustumProjection();
	f->SetMatrix(NULL);
	f->SetDepthTest(true);
	f->SetDepthTestFunc(eDepthTestFunc_LessOrEqual);
	f->SetDepthWrite(true);
	f->SetChannelMode(eMaterialChannelMode_RGBA);
	f->SetAlphaMode(eMaterialAlphaMode_Solid);
	f->SetBlendMode(eMaterialBlendMode_None);
	const bool restoreCull = f->SetCullActive(false);
	const bool restoreStencil = f->SetStencilActive(false);
	const bool restoreScissor = f->SetScissorActive(false);

	if(surface) DrawSurface(f,settings,spot,zoom);
	else
	{
		iGpuProgram* program = mSpheres.mpProgram;
		f->SetProgram(program);
		program->SetFloat(program->GetVariableId("radius"),0.52f * settings.GetSpacing());
		f->SetVertexBuffer(mpBuffer);
		f->DrawCurrent();
	}
	if(settings.mbDiffuseParticles && settings.mfDiffuseOpacity > 0 && !mbDiffuseFailed)
		DrawDiffuse(f,world,surface);
	f->SetVertexBuffer(NULL);
	f->SetTextureRange(NULL,0,3);
	f->SetProgram(NULL);
	if(restoreScissor) f->SetScissorActive(true);
	if(restoreStencil) f->SetStencilActive(true);
	if(restoreCull) f->SetCullActive(true);
}

// Keep lighting bounded to the camera's dominant ambient box and point
// light (including the lantern). Reflections sample the fully lit scene.
static void SetFluidLight(cRendererCallbackFunctions* f, iGpuProgram* program)
{
	cRenderList* list = f->GetSettings()->mpRenderList;
	const cVector3f eye = f->GetFrustum()->GetOrigin();
	cLightBox* room = NULL;
	iLight* best = NULL;
	float score = 0;
	for(int i = 0; list && i < list->GetLightNum(); ++i)
	{
		iLight* light = list->GetLight(i);
		if(light->GetLightType() == eLightType_Box)
		{
			cLightBox* box = static_cast<cLightBox*>(light);
			if((!room || box->GetBoxLightPrio() > room->GetBoxLightPrio()) &&
				cMath::CheckPointInBVIntersection(eye,*box->GetBoundingVolume()))
				room = box;
			continue;
		}
		if(light->GetLightType() != eLightType_Point || light->GetRadius() <= 0) continue;
		const cColor& color = light->GetDiffuseColor();
		const float d = cMath::Vector3Dist(eye,light->GetWorldPosition()) / light->GetRadius();
		const float weight = (color.r + color.g + color.b) * color.a / (1 + d*d);
		if(weight > score)
		{
			score = weight;
			best = light;
		}
	}
	program->SetVec3f(program->GetVariableId("roomHalfSize"),room ? room->GetSize() * 0.5f : cVector3f(0));
	if(room)
	{
		program->SetVec3f(program->GetVariableId("roomCenter"),room->GetWorldPosition());
		program->SetColor3f(program->GetVariableId("roomLight"),room->GetDiffuseColor());
	}
	int pos = program->GetVariableId("lightPosition");
	if(!best)
	{
		program->SetVec4f(pos,0,0,0,0);
		return;
	}
	const cVector3f v = cMath::MatrixMul(f->GetFrustum()->GetViewMatrix(),best->GetWorldPosition());
	program->SetVec4f(pos,v.x,v.y,v.z,best->GetRadius());
	program->SetColor4f(program->GetVariableId("lightColor"),best->GetDiffuseColor());
}

void cLuxFlexRenderer::DrawDiffuse(cRendererCallbackFunctions* f, iPhysicsWorld* world, bool surface)
{
	const auto& particles = world->GetFlexDiffuseParticles();
	if(particles.empty()) return;
	const auto& settings = world->GetFlexSettings();
	f->SetVertexBuffer(NULL);
	if(!ReserveDiffuse(settings.mlMaxDiffuseParticles)) return;

	float* center = mpDiffuseBuffer->GetFloatArray(eVertexBufferElement_Position);
	float* motion = mpDiffuseBuffer->GetFloatArray(eVertexBufferElement_Texture1);
	for(const auto& p : particles)
	{
		WriteQuad(center,p.mvPosition);
		for(int i = 0; i < 4; ++i)
		{
			*motion++ = p.mvVelocity.x;
			*motion++ = p.mvVelocity.y;
			*motion++ = p.mvVelocity.z;
			*motion++ = p.mfLife;
		}
	}
	const int count = static_cast<int>(particles.size());
	mpDiffuseBuffer->UpdateVertexPrefix(eVertexElementFlag_Position | eVertexElementFlag_Texture1,count * 4);
	mpDiffuseBuffer->SetElementNum(count * 6);

	// The main depth buffer already contains the water. Use the original
	// opaque depth to keep bubbles just below the surface visible.
	auto* program = mDiffuse.mpProgram;
	f->SetProgram(program);
	program->SetFloat(program->GetVariableId("radius"),settings.GetSpacing() * settings.mfDiffuseScale);
	program->SetFloat(program->GetVariableId("opacity"),settings.mfDiffuseOpacity);
	program->SetInt(program->GetVariableId("hasSurface"),surface);
	if(surface)
	{
		// DrawSurface leaves the scene, opaque depth and filtered surface on units 0-2.
		const cVector2l size = mpTargets->mvSize;
		const cVector2l pos = f->GetRenderTargetPos();
		auto* scene = mpGfx->GetCurrentFrameBuffer();
		const int height = scene ? scene->GetSize().y : mpGfx->GetScreenSizeInt().y;
		program->SetVec2f(program->GetVariableId("pixel"),1.0f/size.x,1.0f/size.y);
		program->SetVec2f(program->GetVariableId("viewportOrigin"),float(pos.x),float(height - size.y - pos.y));
		program->SetFloat(program->GetVariableId("turbidity"),settings.mfTurbidity);
		SetFluidLight(f,program);
		f->SetDepthTest(false);
	}
	f->SetDepthWrite(false);
	f->SetBlendMode(eMaterialBlendMode_Alpha);
	f->SetVertexBuffer(mpDiffuseBuffer);
	f->DrawCurrent();
	f->SetBlendMode(eMaterialBlendMode_None);
	f->SetDepthWrite(true);
	f->SetDepthTest(true);
}

// Reuse the two separable filter pairs for camera and spotlight depth.
void cLuxFlexRenderer::FilterDepth(cRendererCallbackFunctions* f, iFrameBuffer** buffer,
	iTexture** tex, const cVector2f& pixel, float sampleScale, bool light)
{
	auto* program = mFilter.mpProgram;
	f->SetProgram(program);
	program->SetVec2f(program->GetVariableId("pixel"),pixel);
	program->SetFloat(program->GetVariableId("sampleScale"),sampleScale);
	program->SetInt(program->GetVariableId("lightPass"),light);
	const int direction = program->GetVariableId("direction");
	const int scale = program->GetVariableId("scale");
	for(int i = 0; i < 4; ++i)
	{
		bool vertical = (i % 2 != 0);
		f->SetFrameBuffer(buffer[vertical ? 0 : 1]);
		f->SetTexture(2,tex[vertical ? 1 : 0]);
		float radius = light ? (i < 2 ? 0.055f : 0.040f) : (i < 2 ? 0.122f : 0.089f);
		program->SetFloat(scale,radius * sampleScale);
		program->SetVec2f(direction,vertical ? 0.f : 1.f,vertical ? 1.f : 0.f);
		f->DrawQuad(cVector3f(-1,-1,0),cVector2f(2,2));
	}
}

void cLuxFlexRenderer::DrawCaustics(cRendererCallbackFunctions* f, cLightSpot* spot, float zoom, const cFlexSettings& settings,
	iFrameBuffer* scene, const cVector2f& origin)
{
	auto& tex = mpCaustics->mpTexture;
	auto& buffer = mpCaustics->mpBuffer;
	const cVector3f corner(-1,-1,0);
	const float step = 1.f/cCaustics::LightSize;
	const cVector2l size = mpTargets->mvSize;
	const cVector2f pixel(1.f/size.x,1.f/size.y);
	const cMatrixf& view = f->GetFrustum()->GetViewMatrix();
	const cMatrixf lightToView = cMath::MatrixMul(view,spot->GetWorldMatrix());
	const cMatrixf viewToSpot = cMath::MatrixMul(spot->GetViewProjMatrix(),cMath::MatrixInverse(view));
	iTexture* shadow = f->GetCurrentShadowMap(spot);

	// Render the very same ellipsoid stream from the light. Its private
	// depth test picks the entry surface, independent of camera visibility.
	cMatrixf projection = spot->GetProjectionMatrix();
	projection.m[0][0] *= zoom;
	projection.m[1][1] *= zoom;
	mpGfx->PushMatrix(eMatrix_Projection);
	mpGfx->SetMatrix(eMatrix_Projection,projection);
	f->SetModelViewMatrix(spot->GetViewMatrix());
	mpGfx->SetClearColor(cColor(0,0));
	mpGfx->SetClearDepth(1);
	f->SetFrameBuffer(buffer[cCaustics::Depth]);
	f->ClearFrameBuffer(eClearFrameBufferFlag_Color | eClearFrameBufferFlag_Depth,false);
	iGpuProgram* p = mEllipsoids.mpProgram;
	f->SetProgram(p);
	p->SetFloat(p->GetVariableId("spacing"),settings.GetSpacing());
	p->SetInt(p->GetVariableId("lightPass"),1);
	p->SetInt(p->GetVariableId("thicknessPass"),0);
	f->SetVertexBuffer(mpBuffer);
	f->DrawCurrent();
	f->SetVertexBuffer(NULL);
	f->SetDepthTest(false);
	f->SetDepthWrite(false);
	FilterDepth(f,buffer,tex,cVector2f(step),FlexSampleScale(settings),true);

	// Trace both paths once per sample, sharing their visibility decisions.
	f->SetFrameBuffer(buffer[cCaustics::Paths]);
	f->SetTexture(2,tex[cCaustics::Depth]);
	f->SetTexture(7,shadow);
	p = mpCaustics->mTrace.mpProgram;
	f->SetProgram(p);
	p->SetFloat(p->GetVariableId("stepUV"),step);
	p->SetFloat(p->GetVariableId("particleRadius"),settings.mfRadius);
	p->SetFloat(p->GetVariableId("gridPixel"),1.f/cCaustics::GridSize);
	p->SetMatrixf(p->GetVariableId("lightToView"),lightToView);
	p->SetMatrixf(p->GetVariableId("viewToSpot"),viewToSpot);
	p->SetMatrixf(p->GetVariableId("camera"),f->GetFrustum()->GetProjectionMatrix());
	p->SetInt(p->GetVariableId("hasShadow"),shadow != NULL);
	f->DrawQuad(corner,cVector2f(2,2));

	// Keep both faces so a fold contributes every overlapping triangle.
	f->SetFrameBuffer(buffer[cCaustics::Flux]);
	f->ClearFrameBuffer(eClearFrameBufferFlag_Color,false);
	f->SetTexture(2,tex[cCaustics::Paths]);
	f->SetTexture(3,tex[cCaustics::Depth]);
	f->SetBlendMode(eMaterialBlendMode_Add);
	p = mpCaustics->mWave.mpProgram;
	f->SetProgram(p);
	p->SetFloat(p->GetVariableId("gridPixel"),1.f/cCaustics::GridSize);
	p->SetFloat(p->GetVariableId("turbidity"),settings.mfTurbidity);
	p->SetVec2f(p->GetVariableId("pixel"),pixel);
	p->SetMatrixf(p->GetVariableId("lightToView"),lightToView);
	p->SetMatrixf(p->GetVariableId("camera"),f->GetFrustum()->GetProjectionMatrix());
	f->SetVertexBuffer(mpCaustics->mpGrid);
	const int reference = p->GetVariableId("reference");
	p->SetInt(reference,0);
	f->DrawCurrent();
	p->SetInt(reference,1);
	f->DrawCurrent();
	f->SetVertexBuffer(NULL);
	mpGfx->PopMatrix(eMatrix_Projection);
	f->SetMatrix(NULL);

	// Update a floating point scene copy. It retains the full intensity
	// of highlights that would otherwise clip before water absorption.
	auto* renderer = static_cast<cRendererDeferred*>(gpBase->mpEngine->GetGraphics()->GetRenderer(eRenderer_Main));
	f->SetTexture(0,renderer->GetGbufferTexture(0));
	f->SetTexture(2,tex[cCaustics::Flux]);
	f->SetTexture(3,renderer->GetGbufferTexture(1));
	f->SetTexture(4,spot->GetFalloffMap());
	f->SetTexture(5,spot->GetSpotFalloffMap());
	f->SetTexture(6,spot->GetGoboTexture());
	f->SetFrameBuffer(buffer[cCaustics::Lit]);
	p = mpCaustics->mReceiver.mpProgram;
	f->SetProgram(p);
	p->SetVec2f(p->GetVariableId("pixel"),pixel);
	p->SetVec2f(p->GetVariableId("viewportOrigin"),origin);
	p->SetVec3f(p->GetVariableId("source"),lightToView.GetTranslation());
	p->SetVec3f(p->GetVariableId("spotAxis"),cMath::MatrixMul3x3(lightToView,cVector3f(0,0,1)));
	p->SetColor3f(p->GetVariableId("color"),spot->GetDiffuseColor());
	p->SetFloat(p->GetVariableId("invRadius"),1.f/spot->GetRadius());
	p->SetFloat(p->GetVariableId("invCone"),1.f/(1.f - spot->GetCosHalfFOV()));
	p->SetMatrixf(p->GetVariableId("viewToSpot"),viewToSpot);
	p->SetInt(p->GetVariableId("hasShadow"),shadow != NULL);
	p->SetInt(p->GetVariableId("hasGobo"),spot->GetGoboTexture() != NULL);
	p->SetInt(p->GetVariableId("packedNormals"),renderer->GetGBufferType() == eDeferredGBuffer_32Bit);
	f->DrawQuad(corner,cVector2f(2,2));
	f->SetTextureRange(NULL,2,7);
	f->SetBlendMode(eMaterialBlendMode_None);

	// Resolve visible shorelines, leaving the lit copy on unit 0 for SSR.
	f->SetFrameBuffer(scene,true);
	f->SetTexture(0,tex[cCaustics::Lit]);
	p = mpCaustics->mBlit.mpProgram;
	f->SetProgram(p);
	p->SetVec2f(p->GetVariableId("pixel"),pixel);
	p->SetVec2f(p->GetVariableId("viewportOrigin"),origin);
	f->DrawQuad(corner,cVector2f(2,2));
	f->SetDepthTest(true);
	f->SetDepthWrite(true);
}

void cLuxFlexRenderer::DrawSurface(cRendererCallbackFunctions* f, const cFlexSettings& settings, cLightSpot* spot, float zoom)
{
	iFrameBuffer* scene = mpGfx->GetCurrentFrameBuffer();
	const cVector2l size = mpTargets->mvSize;
	const cVector2l pos = f->GetRenderTargetPos();
	const int height = scene ? scene->GetSize().y : mpGfx->GetScreenSizeInt().y;
	const cVector2f pixel(1.0f/size.x,1.0f/size.y);
	auto& tex = mpTargets->mpTexture;
	auto& buffer = mpTargets->mpBuffer;

	// The low-level copy binds texture unit 0. Keep the renderer's cached
	// binding in sync, and snapshot both attachments before writing any water.
	iTexture* color = spot ? mpCaustics->mpTexture[cCaustics::Lit] : tex[cTargets::Scene];
	f->SetTexture(0,tex[cTargets::OpaqueDepth]);
	mpGfx->CopyFrameBufferToTexure(tex[cTargets::OpaqueDepth],0,size,0);
	f->SetTexture(0,color);
	mpGfx->CopyFrameBufferToTexure(color,0,size,0);
	f->SetTexture(1,tex[cTargets::OpaqueDepth]);
	const cVector2f origin(float(pos.x),float(height - size.y - pos.y));
	if(spot) DrawCaustics(f,spot,zoom,settings,scene,origin);

	// Reuse the same stream for nearest depth and accumulated thickness.
	iGpuProgram* program = mEllipsoids.mpProgram;
	f->SetProgram(program);
	program->SetVec2f(program->GetVariableId("pixel"),pixel);
	program->SetFloat(program->GetVariableId("spacing"),settings.GetSpacing());
	program->SetInt(program->GetVariableId("lightPass"),0);
	const int thicknessPass = program->GetVariableId("thicknessPass");
	program->SetInt(thicknessPass,0);
	f->SetVertexBuffer(mpBuffer);
	mpGfx->SetClearColor(cColor(0,0));
	mpGfx->SetClearDepth(1);
	f->SetFrameBuffer(buffer[cTargets::Depth]);
	f->ClearFrameBuffer(eClearFrameBufferFlag_Color | eClearFrameBufferFlag_Depth,false);
	f->DrawCurrent();

	f->SetDepthTest(false);
	f->SetDepthWrite(false);
	f->SetBlendMode(eMaterialBlendMode_Add);
	program->SetInt(thicknessPass,1);
	f->SetFrameBuffer(buffer[cTargets::Thickness]);
	f->ClearFrameBuffer(eClearFrameBufferFlag_Color,false);
	f->DrawCurrent();
	f->SetVertexBuffer(NULL);
	f->SetBlendMode(eMaterialBlendMode_None);
	mpGfx->SetClearColor(f->GetSettings()->mClearColor);

	const float sampleScale = FlexSampleScale(settings);
	FilterDepth(f,buffer,tex,pixel,sampleScale,false);

	// The scene depth now includes the liquid for later translucent draws.
	f->SetFrameBuffer(scene,true);
	f->SetDepthTest(true);
	f->SetDepthWrite(true);
	f->SetTexture(2,tex[cTargets::Depth]);
	f->SetTexture(3,tex[cTargets::Thickness]);
	program = mComposite.mpProgram;

	// Filter only the private scene copy. A missing explicit-LOD extension
	// removes the uniform at compile time, preserving the sharp path.
	const int slopeId = program->GetVariableId("coneSlope");
	const bool cone = slopeId >= 0 && settings.mbScreenSpaceReflections &&
		settings.mbGGX && settings.mfSurfaceRoughness > 0;
	if(cone)
	{
		// The caustic resolve is complete and color is no longer a draw
		// target. The texture helpers bind on the active unit.
		f->SetTexture(0,NULL);
		mpGfx->SetActiveTextureUnit(0);
		color->SetUseMipMaps(true);
		color->AutoGenerateMipmaps();
		color->SetFilter(eTextureFilter_Trilinear);
		f->SetTexture(0,color);
	}
	f->SetProgram(program);
	if(slopeId >= 0)
	{
		// A bilinear footprint spans two texels at the selected mip.
		const float r = settings.mfSurfaceRoughness;
		program->SetFloat(slopeId,cone ? 0.5f * r * r : 0.f);
	}
	program->SetVec2f(program->GetVariableId("pixel"),pixel);
	program->SetVec2f(program->GetVariableId("viewportOrigin"),origin);
	program->SetInt(program->GetVariableId("reflections"),settings.mbScreenSpaceReflections ? 1 : 0);
	program->SetInt(program->GetVariableId("useGGX"),settings.mbGGX ? 1 : 0);
	program->SetFloat(program->GetVariableId("surfaceRoughness"),settings.mfSurfaceRoughness);
	program->SetFloat(program->GetVariableId("sampleScale"),sampleScale);
	program->SetFloat(program->GetVariableId("turbidity"),settings.mfTurbidity);
	program->SetVec3f(program->GetVariableId("scatteringColor"),settings.mvScatteringColor);
	SetFluidLight(f,program);
	f->DrawQuad(cVector3f(-1,-1,0),cVector2f(2,2));
	if(cone)
	{
		// The next caustic pass must not auto-generate on FBO unbind.
		mpGfx->SetActiveTextureUnit(0);
		color->SetUseMipMaps(false);
		color->SetFilter(eTextureFilter_Bilinear);
	}
}

enum class eFlexQuad { Sphere, Ellipsoid, Diffuse };

static iVertexBuffer* CreateParticleBuffer(iLowLevelGraphics* gfx, int capacity, eFlexQuad type)
{
	auto* buffer = gfx->CreateVertexBuffer(eVertexBufferType_Hardware,eVertexBufferDrawType_Tri,
		eVertexBufferUsageType_Stream,capacity * 4,capacity * 6);
	if(!buffer) return NULL;

	const auto add = [&](eVertexBufferElement element, int components)
	{
		buffer->CreateElementArray(element,eVertexBufferElementFormat_Float,components);
		buffer->ResizeArray(element,capacity * 4 * components);
	};
	add(eVertexBufferElement_Position,3);
	add(eVertexBufferElement_Texture0,2);
	if(type == eFlexQuad::Diffuse)
		add(eVertexBufferElement_Texture1,4); // Velocity and remaining life.
	else if(type == eFlexQuad::Ellipsoid)
	{
		for(auto e : {eVertexBufferElement_Texture1,eVertexBufferElement_Texture2,eVertexBufferElement_Texture3})
			add(e,3);
	}
	// Quad corners and topology are immutable for all three streams.
	buffer->ResizeIndices(capacity * 6);
	float* uv = buffer->GetFloatArray(eVertexBufferElement_Texture0);
	unsigned int* indices = buffer->GetIndices();
	const float corners[] = {-1,-1, -1,1, 1,1, 1,-1};
	for(int i = 0; i < capacity; ++i)
	{
		uv = std::copy_n(corners,8,uv);
		for(int j : {0, 1, 2, 2, 3, 0}) *indices++ = i * 4 + j;
	}
	if(buffer->Compile(0)) return buffer;
	hplDelete(buffer);
	Warning("FleX vertex buffer creation failed.\n");
	return NULL;
}

bool cLuxFlexRenderer::ReserveParticles(int capacity, bool axes)
{
	if(capacity < 1 || capacity > cFlexSettings::ParticleLimit) return false;
	if(mpBuffer && mpBuffer->GetVertexNum() >= capacity * 4 && (!axes || mbHasAxes)) return true;
	if(mpBuffer) hplDelete(mpBuffer);
	mbHasAxes = axes;
	mpBuffer = CreateParticleBuffer(mpGfx,capacity,axes ? eFlexQuad::Ellipsoid : eFlexQuad::Sphere);
	return mpBuffer != NULL;
}

bool cLuxFlexRenderer::ReserveDiffuse(int capacity)
{
	if(mbDiffuseFailed || capacity < 1 || capacity > cFlexSettings::DiffuseParticleLimit) return false;
	if(mpDiffuseBuffer && mpDiffuseBuffer->GetVertexNum() >= capacity * 4) return true;
	if(!mDiffuse.mpProgram && (mpGfx->GetCaps(eGraphicCaps_MaxTextureImageUnits) < 3 ||
		mpGfx->GetCaps(eGraphicCaps_MaxTextureCoordUnits) < 2 ||
		!mDiffuse.Create(mpGfx,"FlexDiffuse",DiffuseVS,DiffuseFS) ||
		!mDiffuse.mpProgram->SetSamplerToUnit("scene",0) ||
		!mDiffuse.mpProgram->SetSamplerToUnit("opaqueDepth",1) ||
		!mDiffuse.mpProgram->SetSamplerToUnit("surface",2)))
	{
		Warning("FleX diffuse shader unavailable. Continuing without spray.\n");
		mbDiffuseFailed = true;
		return false;
	}
	if(mpDiffuseBuffer) hplDelete(mpDiffuseBuffer);
	mpDiffuseBuffer = CreateParticleBuffer(mpGfx,capacity,eFlexQuad::Diffuse);
	mbDiffuseFailed = mpDiffuseBuffer == NULL;
	return !mbDiffuseFailed;
}
