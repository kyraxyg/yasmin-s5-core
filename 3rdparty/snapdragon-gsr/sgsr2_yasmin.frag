#version 450

//============================================================================================================
//
//                  Copyright (c) 2024, Qualcomm Innovation Center, Inc. All rights reserved.
//                              SPDX-License-Identifier: BSD-3-Clause
//
//============================================================================================================
//
// Snapdragon Game Super Resolution 2 (github.com/SnapdragonStudios/snapdragon-gsr, sgsr/v2,
// glsl_2_pass_fs), changed for YasminS5:
//   * the convert pass (motion and depth clip) runs inside the upscale pass, for one input texel;
//   * motion is a UV displacement of the guest plus a constant bias, not an encoded velocity;
//   * depth may be reversed or missing;
//   * colours are HDR: they are compressed with c / (1 + max(c)) for filtering and expanded after;
//   * history outside the previous frame is ignored instead of clamped to its edge;
//   * the result goes to two attachments, the frame and the history the guest reads next frame.

layout(location = 0) out vec4 Frame;
layout(location = 1) out vec4 History;

layout(set = 0, binding = 0) uniform sampler2D InputVelocity;
layout(set = 0, binding = 1) uniform sampler2D InputColor;
layout(set = 0, binding = 2) uniform sampler2D PrevOutput;
layout(set = 0, binding = 3) uniform sampler2D InputDepth;

// TemporalUpscale::Push (temporalUpscalePolicy.h)
layout(push_constant) uniform Params
{
	vec2  renderSize;
	vec2  outputSize;
	vec2  jitterOffset; // input texels: the scene point of output uv lies at uv * renderSize + this
	vec2  motionBias;   // uv
	vec2  scaleRatio;
	float cameraFovAngleHor;
	float minLerpContribution;
	float reset;
	uint  flags;
} params;

const uint FLAG_MOTION         = 1u;
const uint FLAG_DEPTH          = 2u;
const uint FLAG_DEPTH_REVERSED = 4u;

float FastLanczos(float base)
{
	float y = base - 1.0;
	float y2 = y * y;
	return (0.75 * y + y2) * y2;
}

float Max3(vec3 c) { return max(c.x, max(c.y, c.z)); }

vec3 Compress(vec3 c)
{
	c = clamp(c, vec3(0.0), vec3(10000.0)); // also drops NaN and infinity
	return c / (1.0 + Max3(c));
}

vec3 Expand(vec3 c)
{
	c = max(c, vec3(0.0));
	return c / max(1.0 - Max3(c), 1.0e-4);
}

float Min4(vec4 v) { return min(min(v.x, v.y), min(v.z, v.w)); }

vec4 Depths(vec2 uv)
{
	vec4 d = textureGather(InputDepth, uv, 0);
	return (params.flags & FLAG_DEPTH_REVERSED) != 0u ? 1.0 - d : d;
}

// 1 where the texel belongs to an edge between near and far surfaces.
float DepthClip(ivec2 pos)
{
	if ((params.flags & FLAG_DEPTH) == 0u) return 0.0;
	vec2 rcp = 1.0 / params.renderSize;
	// the 4x4 texels from pos - 1 to pos + 2; each gather is centred between its four texels
	vec2 corner   = vec2(pos) * rcp;
	vec4 btmLeft  = Depths(corner);
	vec4 btmRight = Depths(corner + vec2(2.0, 0.0) * rcp);
	vec4 topLeft  = Depths(corner + vec2(0.0, 2.0) * rcp);
	vec4 topRight = Depths(corner + vec2(2.0, 2.0) * rcp);
	float maxC = min(min(min(btmLeft.y, btmRight.x), topLeft.z), topRight.w);
	if (maxC >= 1.0 - 1.0e-05) return 0.0;
	float separation = 1.37e-05 * params.cameraFovAngleHor * length(params.renderSize) * (1.0 - maxC);
	const float EPSILON = 1.19e-07;
	float weight = clamp(separation / (abs(maxC - Min4(btmLeft)) + EPSILON), 0.0, 1.0);
	weight += clamp(separation / (abs(maxC - Min4(btmRight)) + EPSILON), 0.0, 1.0);
	weight += clamp(separation / (abs(maxC - Min4(topLeft)) + EPSILON), 0.0, 1.0);
	weight += clamp(separation / (abs(maxC - Min4(topRight)) + EPSILON), 0.0, 1.0);
	return clamp(1.0 - weight * 0.25, 0.0, 1.0);
}

void main()
{
	vec2 Hruv     = gl_FragCoord.xy / params.outputSize;
	vec2 Jitteruv = clamp(Hruv + params.jitterOffset / params.renderSize, 0.0, 1.0);
	ivec2 last     = ivec2(params.renderSize) - 1;
	ivec2 InputPos = min(ivec2(Jitteruv * params.renderSize), last);

	vec2 moved = params.motionBias;
	if ((params.flags & FLAG_MOTION) != 0u) moved += texelFetch(InputVelocity, InputPos, 0).xy;
	vec2 Motion = 2.0 * moved; // the original works in NDC
	vec2 PrevUV = Hruv - moved;
	float depthfactor = DepthClip(InputPos);
	bool offscreen = any(lessThan(PrevUV, vec2(0.0))) || any(greaterThan(PrevUV, vec2(1.0)));
	bool restart = params.reset > 0.5 || offscreen;
	vec3 HistoryColor = restart ? vec3(0.0) : Compress(textureLod(PrevOutput, PrevUV, 0.0).xyz);

	// upsample and compute the colour box of the neighbourhood
	float biasmax     = params.scaleRatio.x;
	float biasmin     = max(1.0, 0.3 + 0.3 * biasmax);
	float kernelbias  = 0.5 * mix(biasmax, biasmin, 0.25 * depthfactor);
	float kernelbias2 = kernelbias * kernelbias;
	float motion_viewport_len = length(Motion * params.outputSize);
	float curvebias = mix(-2.0, -3.0, clamp(motion_viewport_len * 0.02, 0.0, 1.0));
	vec2 srcpos_srcOutputPos = vec2(InputPos) + 0.5 - params.jitterOffset - Hruv * params.renderSize;

	vec4  Upsampledcw   = vec4(0.0);
	vec3  rectboxcenter = vec3(0.0);
	vec3  rectboxvar    = vec3(0.0);
	float rectboxweight = 0.0;
	vec3  rectboxmin    = vec3(1.0);
	vec3  rectboxmax    = vec3(0.0);
	const ivec2 offsets[5] = ivec2[](ivec2(0, 1), ivec2(1, 0), ivec2(-1, 0), ivec2(0, 0), ivec2(0, -1));
	for (int i = 0; i < 5; i++)
	{
		vec3  samplecolor = Compress(texelFetch(InputColor, clamp(InputPos + offsets[i], ivec2(0), last), 0).xyz);
		vec2  baseoffset  = srcpos_srcOutputPos + vec2(offsets[i]);
		float distance2   = dot(baseoffset, baseoffset);
		float weight      = FastLanczos(clamp(distance2 * kernelbias2, 0.0, 1.0));
		Upsampledcw += vec4(samplecolor * weight, weight);
		float boxweight = exp(distance2 * curvebias);
		rectboxmin = min(rectboxmin, samplecolor);
		rectboxmax = max(rectboxmax, samplecolor);
		rectboxcenter += samplecolor * boxweight;
		rectboxvar    += samplecolor * samplecolor * boxweight;
		rectboxweight += boxweight;
	}
	rectboxcenter /= rectboxweight;
	rectboxvar     = sqrt(abs(rectboxvar / rectboxweight - rectboxcenter * rectboxcenter));

	// FastLanczos is exactly 0 for a sample at the edge of the kernel
	vec3 upsampled = abs(Upsampledcw.w) > 1.0e-5 ? Upsampledcw.xyz / Upsampledcw.w : rectboxcenter;
	Upsampledcw.xyz = clamp(upsampled, rectboxmin - 0.075, rectboxmax + 0.075);
	Upsampledcw.w   = max(Upsampledcw.w * (1.0 / 3.0), 0.0);

	float baseupdate = 1.0 - depthfactor;
	baseupdate = min(baseupdate, mix(baseupdate, Upsampledcw.w * 10.0, clamp(10.0 * motion_viewport_len, 0.0, 1.0)));
	baseupdate = min(baseupdate, mix(baseupdate, Upsampledcw.w, clamp(motion_viewport_len * 0.05, 0.0, 1.0)));
	float basealpha = baseupdate;

	const float EPSILON = 1.192e-07;
	float boxscale = max(depthfactor, clamp(motion_viewport_len * 0.05, 0.0, 1.0));
	vec3  sboxvar  = rectboxvar * mix(params.scaleRatio.y, 1.0, boxscale);
	rectboxmax = min(rectboxmax, rectboxcenter + sboxvar);
	rectboxmin = max(rectboxmin, rectboxcenter - sboxvar);

	vec3 clampedcolor = clamp(HistoryColor, rectboxmin, rectboxmax);
	// still pixels (under a tenth of a 1080p pixel) may keep detail outside the box of this frame
	float startLerpValue = abs(Motion.x) + abs(Motion.y) > 1.0e-4 ? 0.0 : params.minLerpContribution;
	bool  outside = any(greaterThan(rectboxmin, HistoryColor)) || any(greaterThan(HistoryColor, rectboxmax));
	float lerpcontribution = outside ? startLerpValue : 1.0;
	HistoryColor = mix(clampedcolor, HistoryColor, lerpcontribution);
	basealpha    = mix(min(basealpha, 0.1), basealpha, lerpcontribution);

	float alphasum = max(EPSILON, basealpha + Upsampledcw.w);
	float alpha    = restart ? 1.0 : clamp(Upsampledcw.w / alphasum, 0.0, 1.0);

	vec4 result = vec4(Expand(mix(HistoryColor, Upsampledcw.xyz, alpha)), 1.0);
	Frame   = result;
	History = result;
}
