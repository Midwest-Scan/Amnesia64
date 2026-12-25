// SPDX-License-Identifier: GPL-3.0-or-later

#include "LuxFlexRenderer.h"

// Draw the solver's world-space positions as a single batch of sphere impostors.
// Only the centers change each frame. Keep shader ownership local since these
// strings do not pass through the resource manager.
cLuxFlexRenderer::cLuxFlexRenderer(iLowLevelGraphics* apGfx)
{
	static const char* vertex = R"glsl(#version 120
uniform float radius;
varying vec3 center, eyePoint;
void main()
{
	center = (gl_ModelViewMatrix * gl_Vertex).xyz;
	// Project a conservative bound, including spheres at the screen edges.
	vec2 extent = radius * (abs(center.xy) - center.z) / max(-center.z - radius, 0.001);
	eyePoint = center + vec3(gl_MultiTexCoord0.xy * extent, 0.0);
	gl_Position = gl_ProjectionMatrix * vec4(eyePoint, 1.0);
}
)glsl";
	static const char* fragment = R"glsl(#version 120
uniform float radius;
varying vec3 center, eyePoint;
void main()
{
	// Intersect the view ray with the sphere and write actual surface depth.
	vec3 ray = normalize(eyePoint);
	vec3 offset = dot(ray, center) * ray - center;
	float d = radius * radius - dot(offset, offset);
	if (d < 0.0) discard;
	vec3 n = (offset - ray * sqrt(d)) / radius;
	vec4 hit = gl_ProjectionMatrix * vec4(center + radius * n, 1.0);
	if (hit.z < -hit.w) discard;
	gl_FragDepth = 0.5 * (hit.z / hit.w + 1.0);

	vec3 light = normalize(vec3(-0.4, 0.8, 0.6));
	float diffuse = max(dot(n, light), 0.0);
	float highlight = pow(max(dot(n, normalize(light - ray)), 0.0), 48.0);
	vec3 color = mix(vec3(0.02, 0.16, 0.34), vec3(0.12, 0.77, 0.95), diffuse);
	gl_FragColor = vec4(color + 0.7 * highlight, 1.0);
}
)glsl";

	mpVertex = apGfx->CreateGpuShader("FlexSphereVS", eGpuShaderType_Vertex);
	mpFragment = apGfx->CreateGpuShader("FlexSphereFS", eGpuShaderType_Fragment);
	if(!mpVertex || !mpFragment || !mpVertex->CreateFromString(vertex) || !mpFragment->CreateFromString(fragment))
	{
		Warning("FleX particle shader compilation failed.\n");
		return;
	}

	mpProgram = apGfx->CreateGpuProgram("FlexSphere");
	if(!mpProgram) return;
	mpProgram->SetAutoDestroyShaders(false);
	mpProgram->SetShader(eGpuShaderType_Vertex, mpVertex);
	mpProgram->SetShader(eGpuShaderType_Fragment, mpFragment);
	if(mpProgram->Link()) mlRadius = mpProgram->GetVariableId("radius");
	if(mlRadius < 0) Warning("FleX sphere program is unavailable.\n");
}

cLuxFlexRenderer::~cLuxFlexRenderer()
{
	if(mpBuffer) hplDelete(mpBuffer);
	if(mpProgram) hplDelete(mpProgram);
	if(mpVertex) hplDelete(mpVertex);
	if(mpFragment) hplDelete(mpFragment);
}

void cLuxFlexRenderer::Draw(cRendererCallbackFunctions* apFunctions, const std::vector<cVector3f>& avParticles)
{
	if(mlRadius < 0 || avParticles.empty()) return;
	const int lCount = (int)avParticles.size();
	if(!mpBuffer || lCount * 4 > mpBuffer->GetVertexNum())
		CreateBuffer(apFunctions->GetLowLevelGfx(), lCount);
	if(!mpBuffer) return;

	float* p = mpBuffer->GetFloatArray(eVertexBufferElement_Position);
	for(const cVector3f& v : avParticles)
		for(int j = 0; j < 4; ++j)
		{
			*p++ = v.x;
			*p++ = v.y;
			*p++ = v.z;
		}
	mpBuffer->UpdateData(eVertexElementFlag_Position, false);
	mpBuffer->SetElementNum(lCount * 6);

	apFunctions->SetNormalFrustumProjection();
	apFunctions->SetMatrix(NULL);
	apFunctions->SetDepthTest(true);
	apFunctions->SetDepthTestFunc(eDepthTestFunc_LessOrEqual);
	apFunctions->SetDepthWrite(true);
	apFunctions->SetChannelMode(eMaterialChannelMode_RGBA);
	apFunctions->SetAlphaMode(eMaterialAlphaMode_Solid);
	apFunctions->SetBlendMode(eMaterialBlendMode_None);
	const bool bRestoreCull = apFunctions->SetCullActive(false);
	apFunctions->SetProgram(mpProgram);
	mpProgram->SetFloat(mlRadius, 0.52f * iPhysicsWorld::FlexSpacing);
	apFunctions->SetVertexBuffer(mpBuffer);
	apFunctions->DrawCurrent();
	apFunctions->SetVertexBuffer(NULL);
	apFunctions->SetProgram(NULL);
	if(bRestoreCull) apFunctions->SetCullActive(true);
}

void cLuxFlexRenderer::CreateBuffer(iLowLevelGraphics* apGfx, int alCount)
{
	int lCapacity = 1;
	while(lCapacity < alCount) lCapacity *= 2;
	if(mpBuffer) hplDelete(mpBuffer);
	mpBuffer = apGfx->CreateVertexBuffer(eVertexBufferType_Hardware, eVertexBufferDrawType_Tri,
										 eVertexBufferUsageType_Stream, lCapacity * 4, lCapacity * 6);
	if(!mpBuffer) return;
	mpBuffer->CreateElementArray(eVertexBufferElement_Position, eVertexBufferElementFormat_Float, 3);
	mpBuffer->CreateElementArray(eVertexBufferElement_Texture0, eVertexBufferElementFormat_Float, 2);
	mpBuffer->ResizeArray(eVertexBufferElement_Position, lCapacity * 4 * 3);
	for(int i = 0; i < lCapacity; ++i)
	{
		mpBuffer->AddVertexVec3f(eVertexBufferElement_Texture0, cVector3f(-1,-1,0));
		mpBuffer->AddVertexVec3f(eVertexBufferElement_Texture0, cVector3f(-1, 1,0));
		mpBuffer->AddVertexVec3f(eVertexBufferElement_Texture0, cVector3f( 1, 1,0));
		mpBuffer->AddVertexVec3f(eVertexBufferElement_Texture0, cVector3f( 1,-1,0));
		for(int j : {0, 1, 2, 2, 3, 0}) mpBuffer->AddIndex(i * 4 + j);
	}
	if(!mpBuffer->Compile(0))
	{
		hplDelete(mpBuffer);
		mpBuffer = NULL;
		mlRadius = -1;
		Warning("FleX vertex buffer creation failed.\n");
	}
}
