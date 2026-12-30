// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Compiled into Lux so the optional FleX renderer needs no installed shader files.
// All distances are in metres, with positive view depth along -Z.
namespace LuxFlexShaders
{
static const char* SphereVS = R"glsl(#version 120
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
static const char* SphereFS = R"glsl(#version 120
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

// Native diffuse samples are passive tracers. Give airborne spray a short
// streak along its projected motion without stretching slow surface foam.
static const char* DiffuseVS = R"glsl(#version 120
uniform float radius, opacity;
uniform vec4 lightPosition, lightColor;
uniform vec3 roomCenter, roomHalfSize, roomLight;
varying vec2 corner;
varying vec3 lighting;
varying float depth, alpha;
void main()
{
	vec3 p = (gl_ModelViewMatrix * gl_Vertex).xyz;
	vec3 v = mat3(gl_ModelViewMatrix) * gl_MultiTexCoord1.xyz;
	depth = -p.z;
	vec2 motion = v.xy + p.xy * (v.z / max(depth,0.001));
	float speed = length(motion);
	vec2 axis = speed > 0.001 ? motion / speed : vec2(1.0,0.0);
	float stretch = 1.0 + min(2.5,0.004 * speed / radius);
	corner = gl_MultiTexCoord0.xy;
	p.xy += radius * (axis * corner.x * stretch + vec2(-axis.y,axis.x) * corner.y);
	gl_Position = gl_ProjectionMatrix * vec4(p,1.0);
	alpha = opacity * smoothstep(0.0,0.25,gl_MultiTexCoord1.w) / sqrt(stretch);
	alpha *= smoothstep(0.0,4.0 * radius,depth);

	lighting = vec3(0.0);
	if(all(lessThan(abs(gl_Vertex.xyz - roomCenter),roomHalfSize)))
		lighting = roomLight;
	if(lightPosition.w > 0.0)
	{
		vec3 offset = (lightPosition.xyz - p) / lightPosition.w;
		lighting += lightColor.rgb * lightColor.a * max(0.0,1.0 - dot(offset,offset));
	}
}
)glsl";

static const char* DiffuseFS = R"glsl(#version 120
uniform sampler2D scene, opaqueDepth, surface;
uniform vec2 pixel, viewportOrigin;
uniform float radius, turbidity;
uniform bool hasSurface;
varying vec2 corner;
varying vec3 lighting;
varying float depth, alpha;
void main()
{
	float d = 1.0 - dot(corner,corner);
	if(d <= 0.0) discard;
	float coverage = alpha * d * smoothstep(0.0,0.4,d);
	vec3 color = vec3(0.87,0.95,1.0);
	if(hasSurface)
	{
		vec2 uv = (gl_FragCoord.xy - viewportOrigin) * pixel;
		float z = texture2D(opaqueDepth,uv).r;
		float solid = gl_ProjectionMatrix[3][2] / (2.0 * z - 1.0 + gl_ProjectionMatrix[2][2]);
		if(solid <= depth) discard;
		coverage *= smoothstep(0.0,radius,solid - depth);

		// Fade submerged bubbles through the front layer of water. A zero
		// inverse depth denotes a dry pixel, including spray above the pool.
		float invZ = texture2D(surface,uv).r;
		float submerged = max(0.0,depth - 1.0 / max(invZ,0.00001));
		float foam = exp(-6.0 * submerged);
		color = mix(vec3(0.35,0.74,0.86),color,foam);
		coverage *= foam * exp(-turbidity * submerged);
		float ambient = dot(texture2D(scene,uv).rgb,vec3(0.30,0.59,0.11));
		color *= clamp(lighting + vec3(smoothstep(0.0,0.35,ambient)),0.0,1.0);
	}
	gl_FragColor = vec4(color,coverage);
}
)glsl";

static const char* EllipsoidVS = R"glsl(#version 120
uniform float spacing;
varying vec3 ray, localOrigin, rowX, rowY, rowZ;
varying float density;

void main()
{
	vec3 center = (gl_ModelViewMatrix * gl_Vertex).xyz;
	vec3 x = mat3(gl_ModelViewMatrix) * gl_MultiTexCoord1.xyz;
	vec3 y = mat3(gl_ModelViewMatrix) * gl_MultiTexCoord2.xyz;
	vec3 z = mat3(gl_ModelViewMatrix) * gl_MultiTexCoord3.xyz;
	vec3 lengths = vec3(dot(x,x), dot(y,y), dot(z,z));

	// The FleX axes are orthogonal. Their reciprocal basis maps the
	// ellipsoid into a unit sphere, preserving distance along the view ray.
	rowX = x / lengths.x;
	rowY = y / lengths.y;
	rowZ = z / lengths.z;
	localOrigin = -vec3(dot(rowX,center), dot(rowY,center), dot(rowZ,center));

	// Normalize the integrated chord by the volume represented per sample.
	float volume = 4.1887902 * sqrt(lengths.x * lengths.y * lengths.z);
	density = spacing * spacing * spacing / volume;

	// Project the enclosing box, including particles crossing the near plane.
	vec3 extent = sqrt(x*x + y*y + z*z);
	float nearZ = gl_ProjectionMatrix[3][2] / (gl_ProjectionMatrix[2][2] - 1.0);
	vec2 edge = center.xy + gl_MultiTexCoord0.xy * extent.xy;
	vec2 depth = max(vec2(nearZ), -center.z - sign(gl_MultiTexCoord0.xy * edge) * extent.z);
	ray = vec3(edge / depth, -1.0);
	gl_Position = vec4(ray.xy * vec2(gl_ProjectionMatrix[0][0], gl_ProjectionMatrix[1][1]), 0.0, 1.0);
	if(-center.z + extent.z <= nearZ) gl_Position = vec4(2.0,2.0,2.0,1.0);
}
)glsl";

static const char* EllipsoidFS = R"glsl(#version 120
uniform sampler2D opaqueDepth;
uniform vec2 pixel;
uniform bool thicknessPass, lightPass;
varying vec3 ray, localOrigin, rowX, rowY, rowZ;
varying float density;

void main()
{
	vec3 dir = vec3(dot(rowX,ray), dot(rowY,ray), dot(rowZ,ray));
	float invLength2 = 1.0 / dot(dir,dir);
	float mid = -dot(dir,localOrigin) * invLength2;
	vec3 closest = localOrigin + dir * mid;
	float d = 1.0 - dot(closest,closest);
	if(d <= 0.0) discard;

	float halfDepth = sqrt(d * invLength2);
	float front = mid - halfDepth;
	float a = gl_ProjectionMatrix[2][2];
	float b = gl_ProjectionMatrix[3][2];
	float solid = lightPass ? 1e5 : b / (2.0 * texture2D(opaqueDepth,gl_FragCoord.xy * pixel).r - 1.0 + a);
	if(front <= b / (a - 1.0) || front >= solid) discard;

	// First pass retains the nearest surface in a private depth buffer.
	// The additive pass sums only the portion in front of opaque geometry.
	gl_FragDepth = 0.5 * (1.0 - a + b / front);
	float chord = min(2.0 * halfDepth, solid - front) * length(ray);
	gl_FragColor = vec4(thicknessPass ? density * chord : 1.0 / front);
}
)glsl";

static const char* ScreenVS = R"glsl(#version 120
void main()
{
	gl_Position = gl_Vertex;
}
)glsl";

static const char* FilterFS = R"glsl(#version 120
uniform sampler2D surface;
uniform vec2 pixel, direction;
uniform float scale, sampleScale;
uniform bool lightPass;

void main()
{
	vec2 uv = gl_FragCoord.xy * pixel;
	float center = texture2D(surface,uv).r;
	if(center <= 0.0)
	{
		gl_FragColor = vec4(0.0);
		return;
	}

	// Separable bilateral filter. A fixed world-space radius shrinks with
	// distance. Allow a steeper depth slope at grazing angles.
	float z = 1.0 / center;
	float radius = clamp(scale * gl_ProjectionMatrix[1][1] * 0.5 / (pixel.y * z), 2.0, 35.0);
	float sum = 0.0, weights = 1.0;
	float first = 0.0, second = 0.0, moment = 0.0;
	if(lightPass)
	{
		// Opposite taps share a spatial weight but keep separate depth tests.
		for(int i = 1; i <= 14; ++i)
		{
			// Beyond three radii the Gaussian weight is below 1.2e-11.
			float offset = float(i);
			if(offset > 3.0 * radius) break;
			float x = offset / radius;
			vec2 offsetPixels = direction * offset;
			vec2 plus = (gl_FragCoord.xy + offsetPixels) * pixel;
			vec2 minus = (gl_FragCoord.xy - offsetPixels) * pixel;
			vec2 values = vec2(texture2D(surface,plus).r,texture2D(surface,minus).r);
			// Treat out-of-bounds samples like dry texels. The guarded
			// depth difference gives both zero weight.
			if(any(greaterThan(plus,vec2(1.0)))) values.x = 0.0;
			if(any(lessThan(minus,vec2(0.0)))) values.y = 0.0;
			float limit = (0.12 + 0.15 * x) * sampleScale;
			vec2 dz = abs(values - center) * z / max(values,vec2(1e-12));
			vec2 w = exp(-2.8 * x*x) * (1.0 - smoothstep(0.45 * limit, limit, dz));
			vec2 delta = (values - center) * w;
			sum += delta.x + delta.y;
			weights += w.x + w.y;
			first += (w.x - w.y) * offset;
			second += (w.x + w.y) * offset * offset;
			moment += (delta.x - delta.y) * offset;
		}
	}
	else
	{
		for(int i = -14; i <= 14; ++i)
		{
			if(i == 0) continue;
			// Only sample texel centres. Interpolating across a zero (empty)
			// texel invents a surface behind the silhouette.
			float offset = sign(float(i)) * floor(1.45 * abs(float(i)) + 0.5);
			float x = offset / radius;
			vec2 tap = (gl_FragCoord.xy + direction * offset) * pixel;
			if(any(lessThan(tap,vec2(0.0))) || any(greaterThan(tap,vec2(1.0)))) continue;
			float value = texture2D(surface,tap).r;
			if(value <= 0.0) continue;
			float limit = 0.12 * sampleScale + min(1.4, abs(x) * scale * min(16.0,2.0 + z * 2.0));
			float dz = abs(value - center) * z / value;
			float weight = exp(-2.8 * x*x) * (1.0 - smoothstep(0.45 * limit, limit, dz));
			float delta = (value - center) * weight;
			sum += delta;
			weights += weight;
			first += weight * offset;
			second += weight * offset * offset;
			moment += delta * offset;
		}
	}
	// A truncated kernel shifts the apparent depth inward along a slope.
	// Evaluate its local line at the centre to keep grazing rims continuous.
	float mean = sum / weights;
	float slope = (moment - mean * first) / max(1.0,second - first * first / weights);
	gl_FragColor = vec4(center + mean - slope * first / weights);
}
)glsl";

static const char* CompositeFS = R"glsl(#version 120
#ifdef GL_ARB_shader_texture_lod
#extension GL_ARB_shader_texture_lod : enable
uniform float coneSlope;
#endif
uniform sampler2D scene, opaqueDepth, surface, thickness;
uniform vec2 pixel, viewportOrigin;
uniform bool reflections, useGGX;
uniform float surfaceRoughness, turbidity, sampleScale;
uniform vec3 scatteringColor;
uniform vec4 lightPosition, lightColor;
uniform vec3 roomCenter, roomHalfSize, roomLight;

float sceneDepth(vec2 uv)
{
	float z = texture2D(opaqueDepth,uv).r;
	return gl_ProjectionMatrix[3][2] / (2.0 * z - 1.0 + gl_ProjectionMatrix[2][2]);
}

// A single depth texel can span several centimetres at a grazing angle.
// Interpolate projected depth for refraction only. Keep nearest samples
// for reflection tracing and the final foreground check.
float refractedSceneInvZ(vec2 uv)
{
	vec2 texel = uv / pixel - 0.5;
	vec2 base = (floor(texel) + 0.5) * pixel;
	vec2 f = fract(texel);
	float a = texture2D(opaqueDepth,base).r;
	float b = texture2D(opaqueDepth,base + vec2(pixel.x,0.0)).r;
	float c = texture2D(opaqueDepth,base + vec2(0.0,pixel.y)).r;
	float d = texture2D(opaqueDepth,base + pixel).r;
	float depth = mix(mix(a,b,f.x),mix(c,d,f.x),f.y);
	return (2.0 * depth - 1.0 + gl_ProjectionMatrix[2][2]) / gl_ProjectionMatrix[3][2];
}

vec2 projection()
{
	return vec2(gl_ProjectionMatrix[0][0],gl_ProjectionMatrix[1][1]);
}

vec2 project(vec3 p)
{
	return 0.5 - 0.5 * p.xy * projection() / p.z;
}

bool outside(vec2 uv)
{
	return any(lessThan(uv,vec2(0.0))) || any(greaterThan(uv,vec2(1.0)));
}

// Fit a plane to reciprocal depth, which is linear in screen coordinates.
// Center the least-squares fit on the surviving samples so silhouettes and
// particles clipped by a solid don't pull the slope toward the background.
vec3 surfaceNormal(vec2 uv, vec3 p, float invZ, out float coverage, out float confidence)
{
	vec2 sum = vec2(0.0), rhs = vec2(0.0), squares = vec2(0.0);
	float weight = 0.0, xy = 0.0, height = 0.0;
	float expected = 0.0, covered = 0.0, area = 0.0;
	float falloff = mix(0.24,0.10,smoothstep(1.6,4.0,0.006 * sampleScale * projection().y * invZ / pixel.y));
	for(int y = -3; y <= 3; ++y)
	for(int x = -3; x <= 3; ++x)
	{
		vec2 offset = vec2(x,y);
		// Integer offsets 0, 1, 3, 6 keep the centre dense and avoid
		// interpolating with missing depth at the waterline.
		vec2 du = 0.5 * offset * (abs(offset) + 1.0);
		vec2 tap = uv + pixel * du;
		if(outside(tap)) continue;
		float kernel = exp(-falloff * dot(offset,offset));
		expected += kernel;
		// Reuse the innermost 3x3 taps for a tent-filtered coverage mask.
		vec2 tent = max(vec2(0.0),2.0 - abs(offset));
		float local = tent.x * tent.y;
		area += local;
		float value = texture2D(surface,tap).r;
		if(value <= 0.0) continue;
		float d = value - invZ;
		float limit = 0.18 * sampleScale + length(du) * min(0.21,0.017 * p.z * p.z);
		float valid = 1.0 - smoothstep(0.65 * limit,limit,abs(d * p.z) / value);
		float w = kernel * valid;
		covered += local * valid;
		sum += w * du;
		weight += w;
		squares += w * du * du;
		xy += w * du.x * du.y;
		rhs += w * du * d;
		height += w * d;
	}

	// Soften the last few pixels of refraction and tint using the
	// support of the normal fit. Never extend it across dry pixels.
	coverage = (covered / area) * smoothstep(0.42,0.94,weight / expected);
	confidence = smoothstep(0.50,0.94,weight / expected);
	// Regularize the fit for tiny, isolated droplets.
	squares += vec2(0.001) - sum * sum / weight;
	xy -= sum.x * sum.y / weight;
	rhs -= sum * height / weight;
	vec2 slope = (squares.yx * rhs - xy * rhs.yx) / max(1e-6,squares.x * squares.y - xy * xy);
	vec2 scale = 2.0 * pixel / projection();
	return normalize(cross(vec3(scale.x,0,0) - p * slope.x, vec3(0,scale.y,0) - p * slope.y));
}

// Approximate the GGX lobe with a cone around the one refined SSR ray.
// Project the hit footprint into pixels. Grazing angles compress the
// lobe along one axis, so use the diameter of an equal-area circle.
#ifdef GL_ARB_shader_texture_lod
vec3 coneReflection(vec2 uv, float travel, float hitZ, float NoV, vec2 edge)
{
	if(coneSlope <= 0.0) return texture2DLod(scene,uv,0.0).rgb;
	float diameter = coneSlope * travel * projection().y * sqrt(max(NoV,0.0)) / hitZ;
	vec2 margin = edge / pixel;
	float width = min(min(diameter,0.10) / pixel.y,min(margin.x,margin.y));
	if(width <= 1.0) return texture2DLod(scene,uv,0.0).rgb;

	// A planar receiver has linear reciprocal depth, even at grazing
	// angles. Narrow the footprint if it straddles a foreground edge.
	vec2 dx = vec2(pixel.x,0.0) * (0.5 * width);
	vec2 dy = vec2(0.0,pixel.y) * (0.5 * width);
	float z = sceneDepth(uv);
	float x = z / sceneDepth(uv + dx) + z / sceneDepth(uv - dx);
	float y = z / sceneDepth(uv + dy) + z / sceneDepth(uv - dy);
	float split = max(abs(x-2.0),abs(y-2.0));
	width *= 1.0 - 0.85 * smoothstep(0.035,0.16,split);
	return texture2DLod(scene,uv,log2(max(1.0,width))).rgb;
}
#endif

// Distorted transmission coordinates can have large derivatives. Never
// let them choose an implicit mip level when the scene has a mip chain.
vec3 fullScene(vec2 uv)
{
#ifdef GL_ARB_shader_texture_lod
	return texture2DLod(scene,uv,0.0).rgb;
#else
	return texture2D(scene,uv).rgb;
#endif
}

// Intersect a reflected view ray with the original opaque depth. Reject
// discontinuities and fade unreliable edge hits into the environment.
vec4 traceReflection(vec3 origin, vec3 dir, float NoV)
{
	float last = 0.0;
	for(int i = 0; i < 38; ++i)
	{
		float k = float(i);
		float distance = 0.055 + 0.038 * k + 0.0065 * k * k;
		vec3 p = origin + dir * distance;
		if(p.z >= -0.05) break;
		vec2 uv = project(p);
		if(outside(uv)) break;
		float delta = -p.z - sceneDepth(uv);
		if(delta > 0.0)
		{
			if(delta > 0.45 || i == 0) break;
			float lo = last, hi = distance;
			for(int j = 0; j < 5; ++j)
			{
				float mid = 0.5 * (lo + hi);
				vec3 q = origin + dir * mid;
				if(-q.z > sceneDepth(project(q))) hi = mid;
				else lo = mid;
			}
			vec3 hit = origin + dir * hi;
			uv = project(hit);
			vec2 edge = min(uv,1.0 - uv);
			float fade = smoothstep(0.01,0.105,min(edge.x,edge.y)) *
				(1.0 - smoothstep(0.02,0.16,abs(-hit.z - sceneDepth(uv))));
			if(fade <= 0.0) return vec4(0.0);
#ifdef GL_ARB_shader_texture_lod
			return vec4(coneReflection(uv,hi,-hit.z,NoV,edge),fade);
#else
			return vec4(fullScene(uv),fade);
#endif
		}
		last = distance;
	}
	return vec4(0.0);
}

float opticalDepth(vec2 uv, float invZ)
{
	// Average over a fraction of a particle. This prevents individual
	// ellipsoid chords from showing up in refraction on shallow sheets.
	vec2 stepUV = pixel * clamp(0.008 * sampleScale * projection().y * invZ / pixel.y,1.0,4.0);
	float sum = 0.0;
	for(int y = -2; y <= 2; ++y)
	for(int x = -2; x <= 2; ++x)
	{
		float weight = (3.0 - abs(float(x))) * (3.0 - abs(float(y)));
		sum += weight * texture2D(thickness,uv + vec2(x,y) * stepUV).r;
	}
	return sum / 81.0;
}

// Unpolarized dielectric Fresnel for light crossing from air into water.
// The same index ratio drives Snell refraction and both reflection terms.
const float waterEta = 1.0 / 1.333;

float waterFresnel(float cosine)
{
	float c = clamp(cosine,0.0,1.0);
	float t = sqrt(1.0 - waterEta * waterEta * (1.0 - c*c));
	float rs = (waterEta*c - t) / (waterEta*c + t);
	float rp = (c - waterEta*t) / (c + waterEta*t);
	return 0.5 * (rs*rs + rp*rp);
}

// Cook-Torrance BRDF multiplied by the incident cosine. V and L both
// point away from the surface and are expressed in the same space as N.
float waterSpecular(vec3 N, vec3 V, vec3 L)
{
	float NoL = dot(N,L);
	float NoV = dot(N,V);
	if(NoL <= 0.0 || NoV <= 0.0) return 0.0;

	vec3 H = V + L;
	H *= inversesqrt(max(dot(H,H),1e-10));
	float NoH = clamp(dot(N,H),0.0,1.0);
	// Square perceptual roughness and keep a finite lobe at zero.
	float alpha = max(surfaceRoughness * surfaceRoughness,0.01);
	float a2 = alpha * alpha;
	float d = (1.0 - NoH*NoH) + a2 * NoH*NoH;
	float distribution = a2 / (3.14159265 * d*d);

	// Height-correlated Smith visibility, including the 1/(4 NoL NoV) factor.
	float v = NoL * sqrt(a2 + (1.0-a2) * NoV*NoV);
	float l = NoV * sqrt(a2 + (1.0-a2) * NoL*NoL);
	float visibility = 0.5 / max(v+l,1e-6);
	return NoL * distribution * visibility * waterFresnel(dot(V,H));
}

void main()
{
	vec2 uv = (gl_FragCoord.xy - viewportOrigin) * pixel;
	float invZ = texture2D(surface,uv).r;
	if(invZ <= 0.0) discard;
	float z = 1.0 / invZ;
	float solid = sceneDepth(uv);
	float gap = solid - z;
	if(gap <= 0.0) discard;
	vec3 p = vec3((2.0 * uv - 1.0) / projection(),-1.0) * z;
	vec3 view = normalize(p);
	float coverage, confidence;
	vec3 normal = surfaceNormal(uv,p,invZ,coverage,confidence);
	// Fully faded edges must not occlude later translucent draws.
	if(coverage <= 0.0) discard;
	if(dot(normal,view) > 0.0) normal = -normal;
	vec3 ray = reflect(view,normal);
	vec3 worldRay = ray * mat3(gl_ModelViewMatrix);
	vec3 worldNormal = normal * mat3(gl_ModelViewMatrix);
	float NoV = clamp(dot(normal,-view),0.0,1.0);
	float fresnel = useGGX ? waterFresnel(NoV) : 0.09 + 0.91 * pow(1.0 - NoV,3.4);

	// Refract through the estimated thickness, rejecting foreground objects.
	float t = opticalDepth(uv,invZ);
	vec3 bent = p + min(0.73 * t,0.8) * refract(view,normal,useGGX ? waterEta : 0.75);
	vec2 through = bent.z < 0.0 ? project(bent) : uv;

	// Ease the displacement toward each edge independently. Keep the
	// sample at least half a texel inside the visible scene.
	vec2 offset = through - uv;
	vec2 room = mix(uv,1.0 - uv,step(vec2(0.0),offset)) - 0.5 * pixel;
	through = uv + offset * smoothstep(vec2(0.0),max(8.0 * pixel,4.0 * abs(offset)),room);

	// The thickness estimate can carry the ray past the floor. Reciprocal
	// depth is linear along a projected ray and across a planar receiver,
	// so clip the displacement where their depth difference reaches zero.
	float startGap = gap * invZ / solid;
	float endGap = 1.0 / max(-bent.z,0.001) - refractedSceneInvZ(through);
	float fraction = startGap / (startGap - min(endGap,0.0));
	through = mix(uv,through,coverage * fraction);
	if(sceneDepth(through) < z) through = uv;
	vec3 background = fullScene(uv);
	vec3 transmitted = fullScene(through);

	// Use the room light within its bounds, falling back to an estimate
	// from the lit scene outside the box. Unlit water should stay dark.
	vec3 worldPosition = (gl_ModelViewMatrixInverse * vec4(p,1.0)).xyz;
	float luminance = dot(transmitted,vec3(0.30,0.59,0.11));
	vec3 ambient = vec3(smoothstep(0.0,0.28,luminance));
	bool inRoom = all(lessThan(abs(worldPosition - roomCenter),roomHalfSize));
	if(inRoom)
		ambient = clamp(roomLight,0.0,1.0);
	// Integrated particle chords estimate the distance through water in metres.
	// Add neutral particle extinction to the existing water absorption. Blend
	// the two source colors by their share of the extinction in each channel.
	vec3 absorption = vec3(1.55,0.62,0.42);
	vec3 extinction = absorption + vec3(turbidity);
	vec3 illumination = ambient;
	if(turbidity > 0.0)
	{
		// Use smooth lighting for suspended sediment. Using the individual
		// floor texels here would keep their pattern visible in opaque water.
		if(!inRoom && lightPosition.w > 0.0)
		{
			vec3 toLight = (lightPosition.xyz - p) / lightPosition.w;
			float falloff = max(0.0,1.0 - dot(toLight,toLight));
			illumination = clamp(lightColor.rgb * lightColor.a * falloff,0.0,1.0);
		}
		// Stop the scene-derived ambient estimate from imprinting the floor
		// on the surface as the suspended particles obscure it.
		ambient = mix(illumination,ambient,exp(-turbidity * t));
	}
	vec3 source = mix(vec3(0.073,0.236,0.283) * ambient,
		scatteringColor * illumination,vec3(turbidity) / extinction);
	vec3 color = mix(source,transmitted,exp(-extinction * t));
	vec3 environment = mix(vec3(0.105,0.115,0.125),vec3(0.40,0.435,0.48),
		smoothstep(-0.3,0.85,worldRay.y)) * ambient;
	vec4 reflection = vec4(0.0);
	// A one-sided normal fit near the silhouette is too uncertain for a
	// sharp reflected ray. Let the environment take over smoothly there.
	if(reflections && confidence > 0.0) reflection = traceReflection(p + normal * 0.018,ray,NoV);
	color = mix(color,mix(environment,reflection.rgb,reflection.a * confidence),fresnel);

	vec3 skyLight = normalize(vec3(-0.34,1.0,0.28));
	float sky = clamp(dot(worldRay,skyLight),0.0,1.0);
	float skyHighlight = useGGX ? waterSpecular(normal,-view,mat3(gl_ModelViewMatrix)*skyLight)
	                            : pow(sky,115.0) + 0.28 * pow(sky,24.0);
	color += ambient * (vec3(0.020,0.042,0.049) * max(0.0,worldNormal.y) +
		vec3(0.56,0.53,0.48) * confidence * skyHighlight);
	if(lightPosition.w > 0.0)
	{
		vec3 light = lightPosition.xyz - p;
		float dist = max(length(light),0.001);
		float falloff = max(0.0,1.0 - dist / lightPosition.w);
		vec3 L = light / dist;
		float highlight = useGGX ? waterSpecular(normal,-view,L)
		                         : pow(clamp(dot(ray,L),0.0,1.0),96.0);
		color += lightColor.rgb * lightColor.a * highlight * falloff * falloff * confidence;
	}

	// Fade intersections over roughly one projected pixel of depth.
	coverage *= smoothstep(0.0, min(0.015,2.0 * z * pixel.y / projection().y), gap);
	gl_FragColor = vec4(mix(background,color,coverage * smoothstep(0.0,0.04,t)),1.0);
	gl_FragDepth = 0.5 * (1.0 - gl_ProjectionMatrix[2][2] + gl_ProjectionMatrix[3][2] / z);
}
)glsl";
}
