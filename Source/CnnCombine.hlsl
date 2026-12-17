// Combine the predicted luma with the original chroma at the final display size.
Texture2D<float4> src : register(t0);
Texture2D<float> luma : register(t1);
SamplerState linearClamp : register(s1);
float4 main(float4 position : SV_POSITION, float2 uv : TEXCOORD) : SV_Target {
    uint w,h;
    luma.GetDimensions(w,h);
    float3 rgb = src.SampleLevel(linearClamp, uv, 0).rgb;
    // Pixel Shuffle places integer samples at even coordinates.
    float y = luma.SampleLevel(linearClamp, uv - 0.5/float2(w,h), 0);
    return float4(saturate(rgb + (y-dot(rgb,float3(0.2126,0.7152,0.0722)))), 1);
}
