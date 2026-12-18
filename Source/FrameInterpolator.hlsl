// Motion compensated midpoint of two consecutive progressive RGB pictures.
// RGB version of the ADAPTIVE variant in Tests/D3D11FrameInterpolation/memc.hlsl.
// Compiled once per entry point (cs_5_0), "search" also with FIRST for the coarsest level.
// Vectors are in pixels of the pyramid level they belong to, one per 8x8 block.

Texture2D<float>  lumaA    : register(t0); // earlier picture
Texture2D<float>  lumaB    : register(t1); // later picture
Texture2D<float4> flow     : register(t2); // search: A to B in xy, B to A in zw. midpoint: motion, confidence, length
Texture2D<float>  sceneCut : register(t3);
Texture2D<float4> imageA   : register(t4);
Texture2D<float4> imageB   : register(t5);
SamplerState linearClamp   : register(s0);

RWTexture2D<float>  lumaOut  : register(u0);
RWTexture2D<float4> vectors  : register(u1);
RWTexture2D<float4> imageOut : register(u2);

static const float3 lumaWeights = { 0.2126, 0.7152, 0.0722 };

// The thresholds below were tuned on limited range 8-bit luma, so keep that scale.
[numthreads(16, 16, 1)]
void luma(uint3 id : SV_DispatchThreadID)
{
	uint w, h;
	imageA.GetDimensions(w, h);
	if (any(id.xy >= uint2(w, h))) return;
	lumaOut[id.xy] = (16 + 219 * dot(imageA[id.xy].rgb, lumaWeights)) / 255;
}

[numthreads(16, 16, 1)]
void down(uint3 id : SV_DispatchThreadID)
{
	uint w, h;
	lumaA.GetDimensions(w, h);
	if (any(id.xy >= (uint2(w, h) + 1) / 2)) return;
	lumaOut[id.xy] = lumaA.SampleLevel(linearClamp, (2 * id.xy + 1) / float2(w, h), 0);
}

// Coarse luma change detector. The earlier picture is held across hard cuts.
groupshared float changes[256];

[numthreads(16, 16, 1)]
void detect(uint3 id : SV_DispatchThreadID, uint i : SV_GroupIndex)
{
	float2 uv = (id.xy + 0.5) / 16;
	changes[i] = abs(lumaA.SampleLevel(linearClamp, uv, 0) - lumaB.SampleLevel(linearClamp, uv, 0));
	GroupMemoryBarrierWithGroupSync();
	for (uint n = 128; n > 0; n /= 2) {
		if (i < n) changes[i] += changes[i + n];
		GroupMemoryBarrierWithGroupSync();
	}
	if (i == 0) lumaOut[uint2(0, 0)] = (changes[0] * 255 > 36 * 256) ? 1.0 : 0.0;
}

groupshared float2 costs[32];
groupshared float4 choices[32];

// Two independent minimum searches in one workgroup, deterministic on ties.
void reduce(uint i, uint count)
{
	GroupMemoryBarrierWithGroupSync();
	for (uint n = count / 2; n > 0; n /= 2) {
		if (i < n) {
			if (costs[i + n].x < costs[i].x) {
				costs[i].x = costs[i + n].x;
				choices[i].xy = choices[i + n].xy;
			}
			if (costs[i + n].y < costs[i].y) {
				costs[i].y = costs[i + n].y;
				choices[i].zw = choices[i + n].zw;
			}
		}
		GroupMemoryBarrierWithGroupSync();
	}
}

static const int2 neighbours[4] = { int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1) };

// Each lane tests one candidate for both directions.
[numthreads(32, 1, 1)]
void search(uint3 block : SV_GroupID, uint i : SV_GroupIndex)
{
	uint w, h;
	lumaA.GetDimensions(w, h);
	float2 inv = 1.0 / float2(w, h);
	float4 seed = 0, v = 0; // the lanes without a candidate of their own test zero motion
#ifndef FIRST
	int2 parent = block.xy / 2;
	uint pw, ph;
	flow.GetDimensions(pw, ph);
	seed = 2 * flow[parent];
	if (i >= 26 && i < 30)
		v = 2 * flow[clamp(parent + neighbours[i - 26], 0, int2(pw, ph) - 1)];
#endif
	if (i < 25) {
		float2 offset = int2(i % 5, i / 5) - 2;
#ifdef FIRST
		offset *= 2;
#endif
		v = seed + offset.xyxy;
	}
	float2 err = 0;
	[unroll] for (int k = 0; k < 16; k++) {
		float2 p = (block.xy * 8 + uint2(k % 4, k / 4) * 2 + 1) * inv;
		float refA = lumaA.SampleLevel(linearClamp, p, 0);
		float refB = lumaB.SampleLevel(linearClamp, p, 0);
		err += abs(float2(refA - lumaB.SampleLevel(linearClamp, p + v.xy * inv, 0),
		                  refB - lumaA.SampleLevel(linearClamp, p + v.zw * inv, 0)));
	}
	float4 penalty = abs(v - seed) * 0.11 + abs(v) * 0.035;
	costs[i] = err * (255.0 / 16) + penalty.xz + penalty.yw;
	choices[i] = v;
	reduce(i, 32);
	if (i == 0) vectors[block.xy] = choices[0];
}

float4 readFlow(float2 p, float2 grid)
{
	return flow.SampleLevel(linearClamp, p / (8 * grid), 0);
}

// The search gives the motion of blocks in A and in B. Find the motion that passes through each
// block of the missing picture by comparing symmetric warps, and rate how far it can be trusted.
[numthreads(16, 1, 1)]
void midpoint(uint3 block : SV_GroupID, uint i : SV_GroupIndex)
{
	uint w, h, gw, gh;
	lumaA.GetDimensions(w, h);
	flow.GetDimensions(gw, gh);
	float2 inv = 1.0 / float2(w, h), grid = float2(gw, gh);
	float2 center = block.xy * 8 + 4;
	float4 v = flow[block.xy];
	float2 f = readFlow(center - 0.5 * v.xy, grid).xy;
	float2 r = -readFlow(center - 0.5 * v.zw, grid).zw;
	float2 seed = (f + r) * 0.5;
	float2 d = 0; // lane 15 keeps zero motion, its cost survives the reduction
	if (i < 9) d = round(seed) + (int2(i % 3, i / 3) - 1);
	if (i == 9) d = f;
	if (i == 10) d = r;
	if (i == 11) d = v.xy;
	if (i == 12) d = -v.zw;
	if (i == 13) d = seed;
	if (i == 14) d = (v.xy - v.zw) * 0.5;
	float err = 0;
	[unroll] for (int k = 0; k < 16; k++) {
		float2 p = block.xy * 8 + uint2(k % 4, k / 4) * 2 + 1;
		err += abs(lumaA.SampleLevel(linearClamp, (p - 0.5 * d) * inv, 0)
		         - lumaB.SampleLevel(linearClamp, (p + 0.5 * d) * inv, 0));
	}
	costs[i] = err * (255.0 / 16) + 0.09 * length(d - seed) + 0.03 * length(d);
	choices[i] = d.xyxy;
	reduce(i, 16);
	if (i == 0) {
		float2 best = choices[0].xy;
		float2 left = center - 0.5 * best, right = center + 0.5 * best;
		float2 forward = readFlow(left, grid).xy;
		float2 reverse = readFlow(right, grid).zw;
		float mismatch = max(length(forward - best), length(reverse + best));

		float residual = max(0, costs[0].x - 0.09 * length(best - seed) - 0.03 * length(best));
		float still = max(0, costs[15].x - 0.09 * length(seed));
		float gain = saturate((still - residual) / (still + 0.25));
		float consistency = 1 - smoothstep(1.0, 5.0, mismatch / (1 + 0.04 * length(best)));
		float support = smoothstep(0.03, 0.45, gain);
		float match = 1 - smoothstep(4, 20, residual);
		// A clear reduction of the block error can compensate for a noisy vector.
		float confidence = match * lerp(0.15, 1.0, 0.55 * consistency + 0.45 * support);
		confidence = max(confidence, smoothstep(0.55, 0.9, gain));
		if (any(min(left, right) < 0) || any(max(left, right) >= float2(w, h))) confidence = 0;
		vectors[block.xy] = float4(best, confidence, length(best));
	}
}

// Luma difference in 8-bit limited range steps.
float difference(float3 x, float3 y)
{
	return 219 * abs(dot(x - y, lumaWeights));
}

// Blend both warped pictures, falling back to the average of the originals where the motion is doubtful.
[numthreads(16, 16, 1)]
void synth(uint3 id : SV_DispatchThreadID)
{
	uint w, h, gw, gh;
	imageA.GetDimensions(w, h);
	flow.GetDimensions(gw, gh);
	if (any(id.xy >= uint2(w, h))) return;
	float3 origA = imageA[id.xy].rgb;
	if (sceneCut[uint2(0, 0)] > 0.5) {
		imageOut[id.xy] = float4(origA, 1);
		return;
	}
	float3 origB = imageB[id.xy].rgb;
	float2 inv = 1.0 / float2(w, h);
	float2 p = id.xy + 0.5;
	float4 m = readFlow(p, float2(gw, gh));
	float2 delta = m.xy * 0.5;
	float3 warpA = imageA.SampleLevel(linearClamp, (p - delta) * inv, 0).rgb;
	float3 warpB = imageB.SampleLevel(linearClamp, (p + delta) * inv, 0).rgb;
	float moved = difference(warpA, warpB);
	float stayed = difference(origA, origB);
	// Avoid moving stationary detail and reduce errors near occlusions.
	float trust = 1 - smoothstep(3, 28, moved - stayed);
	// Interpolating opposing vectors can create a false stationary region.
	float local = 1 - smoothstep(1, 6, max(0, m.w - length(m.xy)));
	float agreement = 1 - smoothstep(10, 48, moved);
	// Retain cleanly aligned moving edges and protect static overlays.
	float edge = smoothstep(8, 38, stayed) * agreement;
	trust *= lerp(m.z, 1, edge) * local * lerp(0.45, 1.0, agreement);
	imageOut[id.xy] = float4(lerp((origA + origB) * 0.5, (warpA + warpB) * 0.5, trust), 1);
}
