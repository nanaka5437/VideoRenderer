// Anime4K by bloc97 (MIT License, see Anime4KModels/weights.h), the networks of size M.
// Compiled once per entry point (cs_5_0).
// Each network has seven layers with 3x3 filters and a last one that combines the results of all of them.
// The highest luma around each pixel of the first picture limits the luma of the final one, against ringing.
// It is in the alpha channel of the pictures in between, which are neither limited nor clipped.

Texture2D<float4> layers[7] : register(t0); // "middle" only reads the first one
Texture2D<float4> source    : register(t7); // SDR RGB
Texture2D<float>  highest   : register(t8);
SamplerState pointClamp     : register(s0);
SamplerState linearClamp    : register(s1);

cbuffer Weights : register(b0)
{
	float4 weights[73]; // columns of the matrices, then the bias
};

cbuffer Options : register(b1)
{
	bool carried; // upscale: the highest luma is in the source
	bool final;
};

RWTexture2D<float4> result     : register(u0);
RWTexture2D<float>  highestOut : register(u1);

static const float3 lumaWeights = { 0.299, 0.587, 0.114 };

// Positions in the order of the weights.
#define OFFSET(i) int2((i) / 3 - 1, (i) % 3 - 1)

float4 apply(float4 x, uint first)
{
	return mul(x, float4x4(weights[first], weights[first + 1], weights[first + 2], weights[first + 3]));
}

[numthreads(8, 8, 1)]
void first(uint3 id : SV_DispatchThreadID)
{
	float2 size;
	source.GetDimensions(size.x, size.y);
	const float2 uv = (id.xy + 0.5) / size;
	float4 sum = weights[27];
	[unroll] for (int i = 0; i < 9; i++) {
		const float3 x = source.SampleLevel(pointClamp, uv, 0, OFFSET(i)).rgb;
		sum += mul(x, float3x4(weights[3 * i], weights[3 * i + 1], weights[3 * i + 2]));
	}
	result[id.xy] = sum;
}

[numthreads(8, 8, 1)]
void middle(uint3 id : SV_DispatchThreadID)
{
	float2 size;
	layers[0].GetDimensions(size.x, size.y);
	const float2 uv = (id.xy + 0.5) / size;
	float4 sum = weights[72];
	[unroll] for (int i = 0; i < 9; i++) {
		const float4 x = layers[0].SampleLevel(pointClamp, uv, 0, OFFSET(i));
		sum += apply(max(x, 0), 4 * i) + apply(max(-x, 0), 36 + 4 * i);
	}
	result[id.xy] = sum;
}

float4 combine(uint2 pos)
{
	float4 sum = weights[56];
	[unroll] for (int i = 0; i < 7; i++) {
		const float4 x = layers[i][pos];
		sum += apply(max(x, 0), 8 * i) + apply(max(-x, 0), 8 * i + 4);
	}
	return sum;
}

[numthreads(8, 8, 1)]
void restore(uint3 id : SV_DispatchThreadID)
{
	uint2 size;
	source.GetDimensions(size.x, size.y);
	if (any(id.xy >= size)) return;
	result[id.xy] = float4(source[id.xy].rgb + combine(id.xy).rgb, highest[id.xy]);
}

[numthreads(8, 8, 1)]
void upscale(uint3 id : SV_DispatchThreadID)
{
	uint2 size;
	source.GetDimensions(size.x, size.y);
	if (any(id.xy >= size)) return;
	const float4 sum = combine(id.xy);
	[unroll] for (uint i = 0; i < 4; i++) {
		const uint2 pos = 2 * id.xy + uint2(i % 2, i / 2);
		const float2 uv = (pos + 0.5) / (2 * size);
		float4 x = source.SampleLevel(linearClamp, uv, 0);
		if (!carried) x.a = highest.SampleLevel(linearClamp, uv, 0);
		x.rgb += sum[i];
		if (final) x = float4(x.rgb - max(dot(x.rgb, lumaWeights) - x.a, 0), 1);
		result[pos] = x;
	}
}

// Highest luma of 5x5 pixels.
[numthreads(8, 8, 1)]
void highestX(uint3 id : SV_DispatchThreadID)
{
	float2 size;
	source.GetDimensions(size.x, size.y);
	const float2 uv = (id.xy + 0.5) / size;
	float value = 0;
	[unroll] for (int i = -2; i <= 2; i++) {
		value = max(value, dot(source.SampleLevel(pointClamp, uv, 0, int2(i, 0)).rgb, lumaWeights));
	}
	highestOut[id.xy] = value;
}

[numthreads(8, 8, 1)]
void highestY(uint3 id : SV_DispatchThreadID)
{
	float2 size;
	highest.GetDimensions(size.x, size.y);
	const float2 uv = (id.xy + 0.5) / size;
	float value = 0;
	[unroll] for (int i = -2; i <= 2; i++) {
		value = max(value, highest.SampleLevel(pointClamp, uv, 0, int2(0, i)));
	}
	highestOut[id.xy] = value;
}
