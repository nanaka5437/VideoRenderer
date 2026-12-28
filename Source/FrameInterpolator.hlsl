// Motion compensated picture between two consecutive progressive RGB pictures.
// RGB version of the ADAPTIVE variant in Tests/D3D11FrameInterpolation/memc.hlsl, extended by "compare" and "doubt".
// Compiled once per entry point (cs_5_0).
// Vectors are in pixels of the pyramid level they belong to, one per 8x8 block.

Texture2D<float>  lumaA    : register(t0); // earlier picture. synth: doubt
Texture2D<float>  lumaB    : register(t1); // later picture
Texture2D<float4> flow     : register(t2); // search: A to B in xy, B to A in zw. compare, synth: A to B, confidence, length. doubt: differences, length
Texture2D<float>  sceneCut : register(t3);
Texture2D<float4> imageA   : register(t4);
Texture2D<float4> imageB   : register(t5);
SamplerState linearClamp   : register(s0);

cbuffer Constants : register(b0)
{
	float position;  // of the missing picture, from 0 = earlier to 1 = later picture
	float pqScale;   // for pictures with PQ transfer function, otherwise 0
	float lumaSteps; // number of 8-bit steps that 1.0 stands for in the luma textures
	float flowScale; // motion: 1 = the vectors belong to the finest level, 2 = to the next one, because the search ended there
};

RWTexture2D<float>  lumaOut  : register(u0);
RWTexture2D<float4> vectors  : register(u1);
RWTexture2D<float4> imageOut : register(u2);

static const float3 lumaWeights = { 0.2126, 0.7152, 0.0722 };

// All thresholds were tuned on SDR pictures, and blending PQ codes is too dark. The square of a PQ code is close to a gamma code.
float3 toGamma(float3 x)
{
	if (pqScale > 0) {
		x = max(x, 0);
		return pqScale * x * x;
	}
	return x;
}

float3 fromGamma(float3 x)
{
	return pqScale > 0 ? sqrt(max(x, 0) / pqScale) : x;
}

// Limited range luma in 8-bit steps. PQ highlights exceed the SDR range.
[numthreads(16, 16, 1)]
void luma(uint3 id : SV_DispatchThreadID)
{
	uint w, h;
	imageA.GetDimensions(w, h);
	if (any(id.xy >= uint2(w, h))) return;
	lumaOut[id.xy] = (16 + 219 * dot(toGamma(imageA[id.xy].rgb), lumaWeights)) / lumaSteps;
}

[numthreads(16, 16, 1)]
void down(uint3 id : SV_DispatchThreadID)
{
	uint w, h;
	lumaA.GetDimensions(w, h);
	if (any(id.xy >= (uint2(w, h) + 1) / 2)) return;
	lumaOut[id.xy] = lumaA.SampleLevel(linearClamp, (2 * id.xy + 1) / float2(w, h), 0);
}

// Coarse luma change detector. Across hard cuts the nearer picture is shown.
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
	if (i == 0) lumaOut[uint2(0, 0)] = (changes[0] * lumaSteps > 36 * 256) ? 1.0 : 0.0;
}

// GPUs run up to 64 lanes at once, and lanes that a group does not have stay idle. So each group handles several blocks.
static const uint LANES = 64;
groupshared float2 costs[LANES];
groupshared float4 choices[LANES];

// Two independent minimum searches for each block, deterministic on ties. "count" lanes belong to a block, the result is in the first one.
void reduce(uint i, uint count)
{
	GroupMemoryBarrierWithGroupSync();
	for (uint n = count / 2; n > 0; n /= 2) {
		if (i % count < n) {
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

// The coarsest level has 1/8 of the size, so this is 96 pixels in each direction. More range tore more
// contours in the tests without a clear gain.
static const int RANGE = 12;
static const uint SIDE = 2 * RANGE + 1;

// Test all vectors on the coarsest level, each lane every 32nd one for both directions.
[numthreads(LANES, 1, 1)]
void searchFirst(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
	const uint i = lane % 32;
	const uint2 block = uint2(group.x * (LANES / 32) + lane / 32, group.y);
	uint w, h;
	lumaA.GetDimensions(w, h);
	float2 inv = 1.0 / float2(w, h);
	float2 p[16], refs[16];
	int k;
	[unroll] for (k = 0; k < 16; k++) {
		p[k] = (block * 8 + uint2(k % 4, k / 4) * 2 + 1) * inv;
		refs[k] = float2(lumaA.SampleLevel(linearClamp, p[k], 0), lumaB.SampleLevel(linearClamp, p[k], 0));
	}
	float2 best = 1e9;
	float4 choice = 0;
	for (uint n = i; n < SIDE * SIDE; n += 32) {
		float2 v = int2(uint2(n % SIDE, n / SIDE)) - RANGE;
		float2 err = 0;
		[unroll] for (k = 0; k < 16; k++) {
			float2 q = p[k] + v * inv;
			err += abs(refs[k] - float2(lumaB.SampleLevel(linearClamp, q, 0), lumaA.SampleLevel(linearClamp, q, 0)));
		}
		err = err * (lumaSteps / 16) + (abs(v.x) + abs(v.y)) * 0.145;
		if (err.x < best.x) {
			best.x = err.x;
			choice.xy = v;
		}
		if (err.y < best.y) {
			best.y = err.y;
			choice.zw = v;
		}
	}
	costs[lane] = best;
	choices[lane] = choice;
	reduce(lane, 32);
	if (i == 0) vectors[block] = choices[lane];
}

groupshared float2 refs[LANES];
static const int2 neighbours[4] = { int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1) };

// Refine the vectors of the next coarser level. Each lane tests one candidate for both directions.
[numthreads(LANES, 1, 1)]
void search(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
	const uint i = lane % 32;
	const uint2 block = uint2(group.x * (LANES / 32) + lane / 32, group.y);
	uint w, h;
	lumaA.GetDimensions(w, h);
	float2 inv = 1.0 / float2(w, h);
	int2 parent = block / 2;
	uint pw, ph;
	flow.GetDimensions(pw, ph);
	float4 seed = 2 * flow[parent];
	float4 v = 0; // the lanes without a candidate of their own test zero motion
	if (i < 25)
		v = seed + (int2(i % 5, i / 5) - 2).xyxy;
	if (i >= 26 && i < 30)
		v = 2 * flow[clamp(parent + neighbours[i - 26], 0, int2(pw, ph) - 1)];
	// All candidates are compared with the same pixels.
	float2 p = (block * 8 + uint2(i % 4, i / 4 % 4) * 2 + 1) * inv;
	if (i < 16) refs[lane] = float2(lumaA.SampleLevel(linearClamp, p, 0), lumaB.SampleLevel(linearClamp, p, 0));
	GroupMemoryBarrierWithGroupSync();
	float2 err = 0;
	[unroll] for (uint k = 0; k < 16; k++) {
		p = (block * 8 + uint2(k % 4, k / 4) * 2 + 1) * inv;
		err += abs(refs[lane - i + k] - float2(lumaB.SampleLevel(linearClamp, p + v.xy * inv, 0),
		                                       lumaA.SampleLevel(linearClamp, p + v.zw * inv, 0)));
	}
	float4 penalty = abs(v - seed) * 0.11 + abs(v) * 0.035;
	costs[lane] = err * (lumaSteps / 16) + penalty.xz + penalty.yw;
	choices[lane] = v;
	reduce(lane, 32);
	if (i == 0) vectors[block] = choices[lane];
}

float4 readFlow(float2 p, float2 grid)
{
	return flow.SampleLevel(linearClamp, p / (8 * grid), 0);
}

// The search gives the motion of blocks in A and in B. Find the motion that passes through each
// block of the missing picture by comparing both warped pictures, and rate how far it can be trusted.
[numthreads(LANES, 1, 1)]
void motion(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
	const uint i = lane % 16;
	const uint2 block = uint2(group.x * (LANES / 16) + lane / 16, group.y);
	uint w, h, gw, gh;
	lumaA.GetDimensions(w, h);
	flow.GetDimensions(gw, gh);
	float2 inv = 1.0 / float2(w, h), grid = flowScale * float2(gw, gh);
	float2 center = block * 8 + 4;
	float4 v = flowScale * flow[block / uint(flowScale)];
	float2 f = flowScale * readFlow(center - position * v.xy, grid).xy;
	float2 r = -flowScale * readFlow(center - (1 - position) * v.zw, grid).zw;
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
		float2 p = block * 8 + uint2(k % 4, k / 4) * 2 + 1;
		err += abs(lumaA.SampleLevel(linearClamp, (p - position * d) * inv, 0)
		         - lumaB.SampleLevel(linearClamp, (p + (1 - position) * d) * inv, 0));
	}
	costs[lane] = err * (lumaSteps / 16) + 0.09 * length(d - seed) + 0.03 * length(d);
	choices[lane] = d.xyxy;
	reduce(lane, 16);
	if (i == 0) {
		float2 best = choices[lane].xy;
		float2 left = center - position * best, right = center + (1 - position) * best;
		float2 forward = flowScale * readFlow(left, grid).xy;
		float2 reverse = flowScale * readFlow(right, grid).zw;
		float mismatch = max(length(forward - best), length(reverse + best));

		float residual = max(0, costs[lane].x - 0.09 * length(best - seed) - 0.03 * length(best));
		float still = max(0, costs[lane + 15].x - 0.09 * length(seed));
		float gain = saturate((still - residual) / (still + 0.25));
		float consistency = 1 - smoothstep(1.0, 5.0, mismatch / (1 + 0.04 * length(best)));
		float support = smoothstep(0.03, 0.45, gain);
		float match = 1 - smoothstep(4, 20, residual);
		// A clear reduction of the block error can compensate for a noisy vector.
		float confidence = match * lerp(0.15, 1.0, 0.55 * consistency + 0.45 * support);
		confidence = max(confidence, smoothstep(0.55, 0.9, gain));
		if (any(min(left, right) < 0) || any(max(left, right) >= float2(w, h))) confidence = 0;
		vectors[block] = float4(best, confidence, length(best));
	}
}

// Mean squared luma difference of both pictures in each block of the missing picture, with the motion in x, without it in y.
// The length of the motion in z.
[numthreads(8, 8, 1)]
void compare(uint3 id : SV_DispatchThreadID)
{
	uint w, h, gw, gh;
	lumaA.GetDimensions(w, h);
	flow.GetDimensions(gw, gh);
	if (any(id.xy >= uint2(gw, gh))) return;
	float2 inv = 1.0 / float2(w, h);
	float2 sum = 0;
	[unroll] for (int k = 0; k < 16; k++) {
		uint2 q = min(id.xy * 8 + uint2(k % 4, k / 4) * 2, uint2(w, h) - 1);
		float2 p = q + 0.5;
		float2 d = readFlow(p, float2(gw, gh)).xy;
		float moved = lumaA.SampleLevel(linearClamp, (p - position * d) * inv, 0)
		            - lumaB.SampleLevel(linearClamp, (p + (1 - position) * d) * inv, 0);
		float stayed = lumaA[q] - lumaB[q];
		sum += float2(moved * moved, stayed * stayed);
	}
	vectors[id.xy] = float4(sum / 16, flow[id.xy].w, 0);
}

// Drawings that change, objects that appear or vanish and motion beyond the search range have no correct match. The pictures
// moved by the best vectors then still differ in a whole area, where warping would tear contours apart. The distinction from
// noise and fine texture is that the motion did not remove most of the difference. The limits are stricter for long vectors,
// because a wrong match is more likely among more candidates and more visible.
[numthreads(8, 8, 1)]
void doubt(uint3 id : SV_DispatchThreadID)
{
	uint gw, gh;
	flow.GetDimensions(gw, gh);
	if (any(id.xy >= uint2(gw, gh))) return;
	float3 sum = 0;
	[unroll] for (int k = 0; k < 25; k++)
		sum += flow[clamp(int2(id.xy) + int2(k % 5, k / 5) - 2, 0, int2(gw, gh) - 1)].xyz;
	float2 rms = sqrt(sum.xy / 25) * lumaSteps;
	float limit = lerp(1, 0.4, smoothstep(24, 46, sum.z / 25));
	lumaOut[id.xy] = smoothstep(6, 14, rms.x / limit) * smoothstep(0.2, 0.4, rms.x / (rms.y + 1) / limit);
}

// Luma difference in 8-bit limited range steps.
float difference(float3 x, float3 y)
{
	return 219 * abs(dot(x - y, lumaWeights));
}

// Blend both warped pictures, falling back to a blend of the originals where the motion is doubtful.
[numthreads(16, 16, 1)]
void synth(uint3 id : SV_DispatchThreadID)
{
	uint w, h, gw, gh;
	imageA.GetDimensions(w, h);
	flow.GetDimensions(gw, gh);
	if (any(id.xy >= uint2(w, h))) return;
	float4 origA = imageA[id.xy];
	float4 origB = imageB[id.xy];
	if (sceneCut[uint2(0, 0)] > 0.5) {
		imageOut[id.xy] = position > 0.5 ? origB : origA;
		return;
	}
	float2 inv = 1.0 / float2(w, h);
	float2 p = id.xy + 0.5;
	float4 m = readFlow(p, float2(gw, gh));
	float4 warpA = imageA.SampleLevel(linearClamp, (p - position * m.xy) * inv, 0);
	float4 warpB = imageB.SampleLevel(linearClamp, (p + (1 - position) * m.xy) * inv, 0);
	warpA.rgb = toGamma(warpA.rgb);
	warpB.rgb = toGamma(warpB.rgb);
	origA.rgb = toGamma(origA.rgb);
	origB.rgb = toGamma(origB.rgb);
	float moved = difference(warpA.rgb, warpB.rgb);
	float stayed = difference(origA.rgb, origB.rgb);
	// Avoid moving stationary detail and reduce errors near occlusions.
	float trust = 1 - smoothstep(3, 28, moved - stayed);
	// Interpolating opposing vectors can create a false stationary region.
	float local = 1 - smoothstep(1, 6, max(0, m.w - length(m.xy)));
	float agreement = 1 - smoothstep(10, 48, moved);
	// Retain cleanly aligned moving edges and protect static overlays.
	float edge = smoothstep(8, 38, stayed) * agreement;
	trust *= lerp(m.z, 1, edge) * local * lerp(0.45, 1.0, agreement);
	trust *= 1 - lumaA.SampleLevel(linearClamp, p / (8 * float2(gw, gh)), 0);
	float4 result = lerp(lerp(origA, origB, position), lerp(warpA, warpB, position), trust);
	imageOut[id.xy] = float4(fromGamma(result.rgb), result.a); // with Anime4K alpha belongs to the picture
}
