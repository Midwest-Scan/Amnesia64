// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

namespace LuxFlexShaders
{
// Each vertex represents an incident spotlight ray. Trace both the original
// beam and its refracted counterpart against the opaque camera depth.
// Store both hit positions together so a miss at a silhouette, screen edge
// or distance limit cannot subtract light without a matching contribution.
static const char* TraceFS = R"glsl(#version 120
uniform sampler2D water, opaqueDepth;
uniform sampler2DShadow shadow;
uniform mat4 lightToView, camera, viewToSpot;
uniform float stepUV, gridPixel;
uniform bool hasShadow;

float sampleZ(vec2 uv)
{
	return texture2D(water,uv).r;
}

float distanceToScene(vec3 point)
{
	// A step can cross a visible receiver just before leaving the view.
	// Treat an exit as the far end of the search interval. The final
	// depth tolerance still rejects any point that remains outside.
	const float outsideView = 1e5;
	if(point.z >= -0.01) return outsideView;
	vec2 uv = 0.5 - 0.5 * point.xy * vec2(camera[0][0],camera[1][1]) / point.z;
	if(any(lessThan(uv,vec2(0.0))) || any(greaterThan(uv,vec2(1.0)))) return outsideView;
	float depth = texture2D(opaqueDepth,uv).r;
	return -point.z - camera[3][2] / (2.0 * depth - 1.0 + camera[2][2]);
}

// Keep the first crossing. A depth jump at the edge of a prop can change
// the sign without a hit, so require the refined point to touch the surface.
float intersectScene(vec3 origin, vec3 direction)
{
	float lo = 0.0;
	float gap = distanceToScene(origin);
	for(int i = 1; i <= 14; ++i)
	{
		float k = float(i);
		float hi = k * (0.025 + k * 0.019);
		float next = distanceToScene(origin + direction * hi);
		if(next >= 0.0 && gap < 0.0)
		{
			for(int j = 0; j < 6; ++j)
			{
				float mid = (lo + hi) * 0.5;
				if(distanceToScene(origin + direction * mid) >= 0.0) hi = mid;
				else lo = mid;
			}
			vec3 point = origin + direction * hi;
			return distanceToScene(point) < max(0.018,-0.006 * point.z) ? hi : -1.0;
		}
		lo = hi;
		gap = next;
	}
	return -1.0;
}

void main()
{
	vec2 uv = gl_FragCoord.xy * gridPixel;
	vec2 proj = vec2(gl_ProjectionMatrix[0][0],gl_ProjectionMatrix[1][1]);
	vec3 d = vec3((uv*2.0-1.0)/proj,-1.0);
	float center = sampleZ(uv);
	gl_FragColor = vec4(0.0);
	if(center <= 0.0) return;
	vec3 p = d / center;
	gl_FragColor = vec4(p,0.0);
	vec3 origin = (lightToView * vec4(p,1.0)).xyz;
	if(hasShadow && shadow2DProj(shadow,viewToSpot * vec4(origin,1.0)).r < 0.5) return;

	// Fit the normal in reciprocal depth, rejecting dry gaps and separate
	// sheets. The two draws must share the same valid incident rays.
	vec2 h = vec2(stepUV * 1.05,0.0);
	vec4 z = vec4(sampleZ(uv+h),sampleZ(uv-h),sampleZ(uv+h.yx),sampleZ(uv-h.yx));
	if(any(lessThanEqual(z,vec4(0.0))) ||
	   any(greaterThan(abs(z-center)*p.z*p.z,vec4(0.10)))) return;
	vec2 slope = (z.xz - z.yw) * 0.5;
	vec2 scale = 2.0 * h.x / proj;
	vec3 n = normalize(cross(vec3(scale.x,0,0)-p*slope.x,vec3(0,scale.y,0)-p*slope.y));
	vec3 ray = normalize(d);
	float direct = intersectScene(origin,mat3(lightToView)*ray);
	if(direct <= 0.008) return;
	vec3 bent = refract(ray,n,1.0/1.333);
	float t = intersectScene(origin,mat3(lightToView)*bent);
	vec3 hit = p + t * bent;
	if(t <= 0.008 || hit.z >= -0.01) return;
	// The straight endpoint lies on the incident ray, so only depth is needed.
	gl_FragColor = vec4(hit,-(p.z + direct*ray.z));
}
)glsl";

static const char* WavefrontVS = R"glsl(#version 120
uniform sampler2D paths;
uniform mat4 lightToView, camera;
uniform vec2 pixel;
uniform float gridPixel;
uniform bool reference;
varying vec2 incident, landing;
varying float valid, edgeWeight;

float edgeDistance(vec4 clip)
{
	vec2 margin = (0.5 - 0.5 * abs(clip.xy) / max(clip.w,0.001)) / pixel;
	return min(margin.x,margin.y);
}

float validPath(vec2 uv)
{
	return texture2DLod(paths,uv,0.0).w > 0.0 ? 1.0 : 0.0;
}

// The grid connects each vertex to four axial neighbours and the two
// corners on its shared diagonal. At the boundary of the valid rays,
// taper both draws to zero across the last triangle.
float raySupport(vec2 uv)
{
	vec2 dx = vec2(gridPixel,0.0);
	vec2 dy = dx.yx;
	return validPath(uv+dx) * validPath(uv-dx) * validPath(uv+dy) * validPath(uv-dy)
		* validPath(uv+dx+dy) * validPath(uv-dx-dy);
}

void main()
{
	vec2 uv = gl_Vertex.xy;
	vec4 path = texture2DLod(paths,uv,0.0);
	incident = (uv*2.0-1.0)/vec2(gl_ProjectionMatrix[0][0],gl_ProjectionMatrix[1][1]);
	valid = path.w > 0.0 ? 1.0 : 0.0;
	vec3 direct = vec3(incident,-1.0) * path.w;
	vec4 directClip = camera * (lightToView * vec4(direct,1.0));
	vec4 bentClip = camera * (lightToView * vec4(path.xyz,1.0));

	// The two footprints can end on different pixels. Fade both draws by
	// the same amount as either endpoint approaches the viewport edge.
	float margin = min(edgeDistance(directClip),edgeDistance(bentClip));
	edgeWeight = smoothstep(0.0,0.045 / pixel.y,margin);
	if(path.w > 0.0) edgeWeight *= raySupport(uv);

	// Select the light-space hit before projection. Selecting between the
	// two clip positions here lost the wavefront on the legacy GL path.
	bool useDirect = reference && path.w > 0.0;
	vec3 hit = useDirect ? direct : path.xyz;
	landing = hit.xy / max(-hit.z,0.01);

	// A missing ray has no footprint. Clip it behind the near plane with
	// zero XY and W so clipped edges project onto their valid endpoints.
	// This avoids rasterizing long triangles toward the screen centre.
	gl_Position = path.w > 0.0 ? camera * (lightToView * vec4(hit,1.0)) : vec4(0.0,0.0,-1.0,0.0);
}
)glsl";

static const char* WavefrontFS = R"glsl(#version 120
uniform sampler2D opaqueDepth;
uniform mat4 camera;
uniform vec2 pixel;
uniform bool reference;
varying vec2 incident, landing;
varying float valid, edgeWeight;

float area(vec2 p)
{
	vec2 a = dFdx(p), b = dFdy(p);
	return abs(a.x*b.y - a.y*b.x);
}

void main()
{
	// Both footprints are measured in the light's projection. Camera
	// foreshortening cancels, and inverted triangles contribute at folds.
	float ratio = area(incident) / max(area(landing),1e-12);
	if(valid < 0.9999) discard;
	float depth = texture2D(opaqueDepth,gl_FragCoord.xy * pixel).r;
	float z = camera[3][2] / (2.0 * depth - 1.0 + camera[2][2]);
	if(abs(1.0/gl_FragCoord.w - z) > max(0.018,0.006*z)) discard;
	// Remove the old illumination once, including where refraction moves
	// the beam away. The target is a signed floating point texture.
	gl_FragColor = vec4(edgeWeight * (reference ? -1.0 : min(ratio,9.0)));
}
)glsl";

// Only adjust this spotlight's diffuse contribution. Reuse HPL's actual
// receiver normals, light falloffs, gobo and current-view shadow comparison.
static const char* ReceiverFS = R"glsl(#version 120
#extension GL_ARB_texture_rectangle : enable
uniform sampler2DRect albedo, normals;
uniform sampler2D opaqueDepth, energy, gobo;
uniform sampler1D radial, angular;
uniform sampler2DShadow shadow;
uniform mat4 viewToSpot;
uniform vec2 pixel, viewportOrigin;
uniform vec3 source, spotAxis, color;
uniform float invRadius, invCone;
uniform bool hasShadow, hasGobo, packedNormals;

float sceneDepth(vec2 uv)
{
	float d = texture2D(opaqueDepth,uv).r;
	return gl_ProjectionMatrix[3][2] / (2.0*d - 1.0 + gl_ProjectionMatrix[2][2]);
}

void main()
{
	vec2 uv = gl_FragCoord.xy * pixel;
	float z = sceneDepth(uv);
	vec2 proj = vec2(gl_ProjectionMatrix[0][0],gl_ProjectionMatrix[1][1]);
	vec3 p = vec3((uv*2.0-1.0)/proj,-1.0) * z;
	vec3 L = (source-p)*invRadius;
	float dist2 = dot(L,L);
	if(dist2 >= 1.0 || dist2 < 1e-8) discard;
	L = normalize(L);
	vec4 spot = viewToSpot * vec4(p,1.0);
	if(spot.w <= 0.0 || any(lessThan(spot.xyz,vec3(0.0))) ||
	   any(greaterThan(spot.xyz,vec3(spot.w)))) discard;
	if(hasShadow && shadow2DProj(shadow,spot).r < 0.5) discard;

	// Smooth subpixel folds without spreading light onto another surface.
	float sum = 0.0, weights = 0.0;
	for(int y=-1; y<=1; ++y)
	for(int x=-1; x<=1; ++x)
	{
		vec2 tap = uv + vec2(x,y) * pixel;
		float w = (2.0-abs(float(x))) * (2.0-abs(float(y)));
		if(abs(sceneDepth(tap) - z) > max(0.02,0.01*z)) continue;
		sum += w * texture2D(energy,tap).r;
		weights += w;
	}
	float focus = clamp(sum / max(weights,1.0),-1.0,4.0);
	// Fade the signed lighting correction where the frame cuts off the wavefront.
	vec2 margin = min(uv,1.0 - uv) / pixel;
	focus *= smoothstep(0.0,0.05 / pixel.y,min(margin.x,margin.y));
	if(abs(focus) < 0.0001) discard;
	vec2 coord = gl_FragCoord.xy + viewportOrigin;
	vec3 normal = texture2DRect(normals,coord).rgb;
	if(packedNormals) normal = 2.0 * normal - 1.0;
	vec3 diffuse = texture2DRect(albedo,coord).rgb * color * max(dot(L,normal),0.0);
	float angle = max(0.0,1.0-dot(L,spotAxis)) * invCone;
	if(hasGobo) diffuse *= texture2DProj(gobo,spot).rgb;
	else
	{
		if(angle >= 1.0) discard;
		diffuse *= texture1D(angular,angle).r;
	}
	float gain = focus > 0.0 ? 1.25 : 0.85;
	gl_FragColor = vec4(gain * focus * texture1D(radial,dist2).r * diffuse,0.0);
}
)glsl";

static const char* BlitFS = R"glsl(#version 120
uniform sampler2D litScene;
uniform vec2 pixel, viewportOrigin;
void main()
{
	gl_FragColor = texture2D(litScene,(gl_FragCoord.xy - viewportOrigin)*pixel);
}
)glsl";
}
