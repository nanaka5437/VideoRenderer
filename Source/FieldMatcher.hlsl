// Finds out which fields of interlaced video belong to the same film picture, and weaves them.
// Compiled once per entry point (cs_5_0).

Texture2D<float>  lumaNow      : register(t0);
Texture2D<float>  lumaBefore   : register(t1); // previous frame
Texture2D<float2> chromaNow    : register(t2);
Texture2D<float2> chromaBefore : register(t3);
Texture2D<float2> combsBefore  : register(t4); // combing in the previous frame, see "comb"
Texture2D<float2> combsEarlier : register(t5); // and in the one before

cbuffer Constants : register(b0)
{
	uint first;  // 0 = the top field is the earlier one, 1 = the bottom field
	uint across; // weave: take the later field of the previous frame instead of the one of this frame
};

RWTexture2D<float2>       combs     : register(u0);
RWByteAddressBuffer       counts    : register(u1);
RWTexture2D<unorm float>  lumaOut   : register(u2);
RWTexture2D<unorm float2> chromaOut : register(u3);

// How far a pixel of the later field lies outside of the range of its neighbors above and below, which belong to the field before.
// Only as far as it has changed since the same line was shown last time, so still detail does not count.
float combing(int2 p, int height, bool previous)
{
	int2 up   = int2(p.x, p.y > 0 ? p.y - 1 : p.y + 1);
	int2 down = int2(p.x, p.y + 1 < height ? p.y + 1 : p.y - 1);
	float later = lumaNow[p];
	float a = later - (previous ? lumaBefore[up] : lumaNow[up]);
	float b = later - (previous ? lumaBefore[down] : lumaNow[down]);
	float c = a * b > 0 ? min(abs(a), abs(b)) : 0;
	return 255 * min(c, abs(later - lumaBefore[p]));
}

groupshared uint sums[2];

// One group for each block of 16x16 pixels. The two field pairs of a frame are its earlier field with the later one of the previous
// frame, in x, and both of its own fields, in y. Counts the blocks that are combed clearly, and those that are combed strongly. Moving
// detail of a film picture looks similar, but it is combed much more when the next picture begins, which is at most three pairs ago.
[numthreads(8, 8, 1)]
void comb(uint3 block : SV_GroupID, uint3 id : SV_GroupThreadID, uint i : SV_GroupIndex)
{
	uint w, h;
	lumaNow.GetDimensions(w, h);
	if (i < 2) sums[i] = 0;
	GroupMemoryBarrierWithGroupSync();
	int2 p = block.xy * 16 + id.xy * 2;
	uint ignored;
	InterlockedAdd(sums[0], (uint)(16 * combing(p + int2(0, first), h, true) + 0.5), ignored);
	InterlockedAdd(sums[1], (uint)(16 * combing(p + int2(0, 1 - first), h, false) + 0.5), ignored);
	GroupMemoryBarrierWithGroupSync();
	if (i == 0) {
		float2 now = min(float2(sums[0], sums[1]) / (16 * 64), 32);
		float2 before = combsBefore[block.xy];
		float recent = max(before.x, before.y);
		float2 limit = 0.5 * max(recent, float2(combsEarlier[block.xy].y, now.x));
		combs[block.xy] = now;
		if (now.x > max(limit.x, 2)) counts.InterlockedAdd(0, 1, ignored);
		if (now.x > max(limit.x, 6)) counts.InterlockedAdd(4, 1, ignored);
		if (now.y > max(limit.y, 2)) counts.InterlockedAdd(8, 1, ignored);
		if (now.y > max(limit.y, 6)) counts.InterlockedAdd(12, 1, ignored);
	}
}

bool isPrevious(uint y)
{
	return across && (y & 1) != first;
}

// One thread for each chroma pixel.
[numthreads(8, 8, 1)]
void weave(uint3 id : SV_DispatchThreadID)
{
	uint w, h;
	chromaNow.GetDimensions(w, h);
	if (any(id.xy >= uint2(w, h))) return;
	chromaOut[id.xy] = isPrevious(id.y) ? chromaBefore[id.xy] : chromaNow[id.xy];
	[unroll] for (uint k = 0; k < 4; k++) {
		uint2 p = 2 * id.xy + uint2(k & 1, k >> 1);
		lumaOut[p] = isPrevious(p.y) ? lumaBefore[p] : lumaNow[p];
	}
}
