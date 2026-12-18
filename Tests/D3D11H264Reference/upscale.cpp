#include "H264Probe.h"
#include "../../Source/CnnModels/weights.h"
#include "../../Source/CnnModels/broadcast.h"
#include "../../Source/CnnModels/adaptive.h"
#include <cmath>
static_assert(std::size(adaptiveWeights) == 1012);
static_assert(std::size(broadcastWeights) == 2492);
#include <fstream>
static_assert(std::size(weights) == 672);
#include <d3dcompiler.h>
#include <chrono>
#include <numeric>
#pragma comment(lib, "d3dcompiler.lib")

#include <pdh.h>
#include <pdhmsg.h>
#include <thread>
#include <string>
#pragma comment(lib, "pdh.lib")
#pragma comment(lib, "winmm.lib")

// Windows GPU Engine counters for this process only. Group engines by WDDM type.
struct Load
{
    PDH_HQUERY query{};
    PDH_HCOUNTER counter{};
    Load()
    {
        CHECK(PdhOpenQueryW(nullptr, 0, &query));
        CHECK(PdhAddEnglishCounterW(query, L"\\GPU Engine(*)\\Utilization Percentage", 0, &counter));
        CHECK(PdhCollectQueryData(query));
    }
    ~Load()
    {
        PdhCloseQuery(query);
    }
    void report()
    {
        CHECK(PdhCollectQueryData(query));
        DWORD bytes = 0, count = 0;
        if (PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &bytes, &count, nullptr) != PDH_MORE_DATA)
            throw E_FAIL;
        Bytes data(bytes);
        auto items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W *>(data.data());
        CHECK(PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &bytes, &count, items));
        auto prefix = L"pid_" + std::to_wstring(GetCurrentProcessId()) + L"_";
        double graphics = 0, decode = 0, copy = 0, other = 0;
        for (DWORD i = 0; i < count; ++i)
        {
            std::wstring name = items[i].szName;
            if (name.find(prefix) != 0 || items[i].FmtValue.CStatus > 1)
                continue;
            double v = items[i].FmtValue.doubleValue;
            if (name.find(L"engtype_3D") != std::wstring::npos)
                graphics += v;
            else if (name.find(L"engtype_VideoDecode") != std::wstring::npos)
                decode += v;
            else if (name.find(L"engtype_Copy") != std::wstring::npos)
                copy += v;
            else if (v > 0)
            {
                other += v;
                printf("other %ls %.3f\n", name.c_str(), v);
            }
        }
        printf("3D=%.3f decode=%.3f copy=%.3f other=%.3f\n", graphics, decode, copy, other);
        if (graphics + decode + copy + other == 0)
            throw E_FAIL;
    }
};

// B_L0_16x16: use the past reference only. No explicit weight overrides.
Bytes phase(UINT mbs, int dx, int dy)
{
    Bits s;
    s.ue(0);
    s.ue(1);
    s.ue(0);
    s.put(4, 2);
    s.put(4, 2);
    s.put(1, 1);
    s.put(3, 0);
    s.ue(0);
    s.ue(0);
    s.put(4, 0);
    s.se(0);
    s.ue(1);
    for (UINT i = 0; i < mbs; ++i)
    {
        s.ue(0);
        s.ue(1);
        s.se(i ? 0 : dx);
        s.se(i ? 0 : dy);
        s.ue(0);
    }
    s.put(1, 1);
    // Repeating nonzero CAVLC pattern has no emulation-prevention sequences.
    Bytes out{0, 0, 1, 1};
    out.insert(out.end(), s.data.begin(), s.data.end());
    out.resize((out.size() + 127) & ~size_t(127));
    return out;
}

constexpr char shader[] = R"(
Texture2D<float> src:register(t0);
Texture2D<float> hor:register(t1);
Texture2D<float> ver:register(t2);
Texture2D<float> diag:register(t3);
Texture2D<float2> uv:register(t4);
RWTexture2D<unorm float> yOut:register(u0);
RWTexture2D<unorm float2> uvOut:register(u1);
#ifdef CNN
#ifdef BROADCAST
#define KERNEL 7
#define ACOUNT 32
#define BCOUNT 24
#else
#define KERNEL 5
#define ACOUNT 16
#define BCOUNT 12
#endif
#define PATCH (KERNEL*KERNEL)
#define BIAS1 (PATCH*ACOUNT)
#define W2 (BIAS1+ACOUNT)
#define BIAS2 (W2+ACOUNT*BCOUNT)
#define W3 (BIAS2+BCOUNT)
#define BIAS3 (W3+4*BCOUNT)
cbuffer Model : register(b0) {float4 params[BIAS3/4+1];}
float coeff(uint i) {return params[i/4][i%4];}
#ifdef ADAPTIVE
cbuffer Correction : register(b1) {float4 extra[253];}
float aw(int i){return extra[i/4][i%4];}
float4 adjust(float patch[25], int x, int y) {
    float p[29];
    [unroll] for(int i=0;i<25;i++)p[i]=patch[i];
    float4 delta;
    float noise=0, gx=0, gy=0, bend=0;
    [unroll] for(int r=0;r<4;r++)
        [unroll] for(int c=0;c<4;c++){
            int i=5*r+c;
            noise+=abs(p[i]-p[i+1]-p[i+5]+p[i+6]);
        }
    [unroll] for(int j=0;j<5;j++){
        gx+=p[5*j+4]-p[5*j];
        gy+=p[20+j]-p[j];
        [unroll] for(int t=0;t<3;t++){
            int u=5*j+t,v=5*t+j;
            bend+=abs(p[u]-2*p[u+1]+p[u+2])+abs(p[v]-2*p[v+5]+p[v+10]);
        }
    }
    p[25]=noise/16;
    p[26]=(abs(gx)+abs(gy))/20;
    p[27]=bend/15;
    p[28]=(((x+1)&7)<2 || ((y+1)&7)<2)?1.0f:0.0f;
    float z=aw(1008);
    [unroll] for(int g=0;g<4;g++)z+=aw(1004+g)*p[25+g];
    float gain=1/(1+exp(-z));
    float h1[20],h2[16];
    [unroll] for(int a=0;a<20;a++){
        float acc=aw(580+a);
        [unroll] for(int k=0;k<29;k++)acc+=aw(29*a+k)*p[k];
        h1[a]=max(0.0f,acc);
    }
    [unroll] for(int b=0;b<16;b++){
        float acc=aw(920+b);
        [unroll] for(int k=0;k<20;k++)acc+=aw(600+20*b+k)*h1[k];
        h2[b]=max(0.0f,acc);
    }
    [unroll] for(int n=0;n<4;n++){
        float acc=aw(1000+n);
        [unroll] for(int k=0;k<16;k++)acc+=aw(936+16*n+k)*h2[k];
        delta[n]=gain*acc;
    }
    return delta;
}
#endif
float4 predict(int2 pos,int2 size) {
    float center=round(src[pos]*255.0);
    float patch[PATCH];
    [unroll] for(int i=0;i<PATCH;i++){
        int2 q=clamp(pos+int2(i%KERNEL,i/KERNEL)-KERNEL/2,0,size-1);
        patch[i]=(round(src[q]*255.0)-center)/32.0;
    }
    float a[ACOUNT];
    [unroll] for(int j=0;j<ACOUNT;j++){
        float sum=coeff(BIAS1+j);
        [unroll] for(int k=0;k<PATCH;k++)sum+=coeff(PATCH*j+k)*patch[k];
        a[j]=max(0.0,sum);
    }
    float b[BCOUNT];
    [unroll] for(int l=0;l<BCOUNT;l++){
        float sum=coeff(BIAS2+l);
        [unroll] for(int m=0;m<ACOUNT;m++)sum+=coeff(W2+l*ACOUNT+m)*a[m];
        b[l]=max(0.0,sum);
    }
    float4 residual=params[BIAS3/4];
    [unroll] for(int n=0;n<4;n++)
        [unroll] for(int r=0;r<BCOUNT;r++)residual[n]+=coeff(W3+n*BCOUNT+r)*b[r];
#ifdef ADAPTIVE
    residual+=adjust(patch,pos.x,pos.y);
#endif
    return saturate((center+32.0*residual)/255.0);
}
#endif
#ifdef SIX_TAP
// One 16x16 block plus a 2-sample left/top and 3-sample right/bottom halo.
groupshared int tile[21][21];
groupshared int horizontal[21][16];
static const int weight[6]={1,-5,20,20,-5,1};
#endif
[numthreads(16,16,1)]
void main(uint3 id:SV_DispatchThreadID, uint3 tid:SV_GroupThreadID, uint lane:SV_GroupIndex) {
 uint2 size;
 uvOut.GetDimensions(size.x,size.y);
 uint2 p=id.xy;
#ifdef SIX_TAP
 int2 base=int2(p)-int2(tid.xy)-2;
 for(uint i=lane;i<441;i+=256){
 int2 coord=clamp(base+int2(i%21,i/21),0,int2(size)-1);
 tile[i/21][i%21]=int(src[coord]*255.0+0.5);
 }
 GroupMemoryBarrierWithGroupSync();
 for(uint j=lane;j<336;j+=256){
 int sumH=0;
 [unroll]for(int k=0;k<6;k++)sumH+=tile[j/16][j%16+k]*weight[k];
 horizontal[j/16][j%16]=sumH;
 }
 GroupMemoryBarrierWithGroupSync();
 if(any(p>=size))return;
 int v=0,d=0;
 [unroll]for(int n=0;n<6;n++){
 v+=tile[tid.y+n][tid.x+2]*weight[n];
 d+=horizontal[tid.y+n][tid.x]*weight[n];
 }
 yOut[p*2]=tile[tid.y+2][tid.x+2]/255.0;
 yOut[p*2+uint2(1,0)]=clamp((horizontal[tid.y+2][tid.x]+16)>>5,0,255)/255.0;
 yOut[p*2+uint2(0,1)]=clamp((v+16)>>5,0,255)/255.0;
 yOut[p*2+1]=clamp((d+512)>>10,0,255)/255.0;
#else
 if(any(p>=size))return;
#ifdef CNN
 float4 sr=predict(int2(p),int2(size));
 yOut[p*2]=sr.x;
 yOut[p*2+uint2(1,0)]=sr.y;
 yOut[p*2+uint2(0,1)]=sr.z;
 yOut[p*2+1]=sr.w;
#else
 yOut[p*2]=src[p];
 yOut[p*2+uint2(1,0)]=hor[p];
 yOut[p*2+uint2(0,1)]=ver[p];
 yOut[p*2+1]=diag[p];
#endif
#endif
 uint2 a=p/2,b=min((p+1)/2,size/2-1);
 float2 sum=uv[a]+uv[b]+uv[uint2(a.x,b.y)]+uv[uint2(b.x,a.y)];
 uvOut[p]=floor(sum*63.75+0.5001)/255.0;
}
)";

void adjust(const Bytes &data, int w, int h, int x, int y, float delta[4])
{
    auto aw = [](int i) { return adaptiveWeights[i]; };
    float p[29];
    for (int k = 0; k < 25; k++)
    {
        int q = std::clamp(y + k / 5 - 2, 0, h - 1) * w + std::clamp(x + k % 5 - 2, 0, w - 1);
        p[k] = (float(data[q]) - data[y * w + x]) / 32;
    }
    float noise = 0, gx = 0, gy = 0, bend = 0;
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++)
        {
            int i = 5 * r + c;
            noise += std::abs(p[i] - p[i + 1] - p[i + 5] + p[i + 6]);
        }
    for (int j = 0; j < 5; j++)
    {
        gx += p[5 * j + 4] - p[5 * j];
        gy += p[20 + j] - p[j];
        for (int t = 0; t < 3; t++)
        {
            int u = 5 * j + t, v = 5 * t + j;
            bend += std::abs(p[u] - 2 * p[u + 1] + p[u + 2]) + std::abs(p[v] - 2 * p[v + 5] + p[v + 10]);
        }
    }
    p[25] = noise / 16;
    p[26] = (std::abs(gx) + std::abs(gy)) / 20;
    p[27] = bend / 15;
    p[28] = (((x + 1) & 7) < 2 || ((y + 1) & 7) < 2) ? 1.0f : 0.0f;
    float z = aw(1008);
    for (int g = 0; g < 4; g++)
        z += aw(1004 + g) * p[25 + g];
    float gain = 1 / (1 + std::exp(-z));
    float h1[20], h2[16];
    for (int a = 0; a < 20; a++)
    {
        float acc = aw(580 + a);
        for (int k = 0; k < 29; k++)
            acc += aw(29 * a + k) * p[k];
        h1[a] = std::max(0.0f, acc);
    }
    for (int b = 0; b < 16; b++)
    {
        float acc = aw(920 + b);
        for (int k = 0; k < 20; k++)
            acc += aw(600 + 20 * b + k) * h1[k];
        h2[b] = std::max(0.0f, acc);
    }
    for (int n = 0; n < 4; n++)
    {
        float acc = aw(1000 + n);
        for (int k = 0; k < 16; k++)
            acc += aw(936 + 16 * n + k) * h2[k];
        delta[n] = gain * acc;
    }
}
// Compare the four GPU phases with scalar FP32 inference on a grid including edges.
template <int K, int A, int B>
void reference(const Bytes &data, int w, int h, int x, int y, int *result, const float *coeffs,
               bool adaptive = false)
{
    float delta[4]{};
    if (adaptive)
        adjust(data, w, h, x, y, delta);
    constexpr int bias1 = K * K * A, w2 = bias1 + A, bias2 = w2 + A * B, w3 = bias2 + B, bias3 = w3 + 4 * B;
    float a[A]{}, b[B]{};
    float center = data[w * y + x];
    for (int i = 0; i < A; i++)
    {
        float sum = coeffs[bias1 + i];
        for (int k = 0; k < K * K; k++)
        {
            int q = std::clamp(y + k / K - K / 2, 0, h - 1) * w + std::clamp(x + k % K - K / 2, 0, w - 1);
            sum += coeffs[i * K * K + k] * (data[q] - center) / 32;
        }
        a[i] = std::max(sum, 0.f);
    }
    for (int i = 0; i < B; i++)
    {
        float sum = coeffs[bias2 + i];
        for (int k = 0; k < A; k++)
            sum += coeffs[w2 + i * A + k] * a[k];
        b[i] = std::max(sum, 0.f);
    }
    for (int i = 0; i < 4; i++)
    {
        float sum = coeffs[bias3 + i];
        for (int k = 0; k < B; k++)
            sum += coeffs[w3 + i * B + k] * b[k];
        result[i] = std::clamp(int(center + 32 * (sum + delta[i]) + 0.5f), 0, 255);
    }
}

bool run(UINT w, UINT height, bool compare, bool reverse, bool cnn, bool quality, bool broadcast,
         bool adaptive)
{
    const UINT h = (height + 15) & ~15u;
    H264Probe gpu(w, h, 5);
    auto &dev = gpu.dev;
    auto &ctx = gpu.ctx;
    ComPtr<ID3D11ComputeShader> cs[5];
    for (int mode = 0; mode <= (adaptive ? 4 : broadcast ? 3 : cnn ? 2 : compare ? 1 : 0); mode++)
    {
        D3D_SHADER_MACRO defs[] = {{mode >= 2 ? "CNN" : "SIX_TAP", "1"},
                                   {mode == 3   ? "BROADCAST"
                                    : mode == 4 ? "ADAPTIVE"
                                                : nullptr,
                                    "1"},
                                   {nullptr, nullptr}};
        // Bytecode is independent of the texture dimensions and device.
        static ComPtr<ID3DBlob> bytecode[5];
        auto &code = bytecode[mode];
        if (!code)
        {
            ComPtr<ID3DBlob> err;
            HRESULT hr = D3DCompile(shader, sizeof(shader) - 1, nullptr, mode ? defs : nullptr, nullptr,
                                    "main", "cs_5_0", 0, 0, &code, &err);
            if (err)
                puts((char *)err->GetBufferPointer());
            CHECK(hr);
        }
        CHECK(dev->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &cs[mode]));
    }
    ComPtr<ID3D11Texture2D> inputs[2], planes[3], output[2], staging[2];
    ComPtr<ID3D11ShaderResourceView> luma[2], chroma[2], half[3];
    ComPtr<ID3D11UnorderedAccessView> uav[2];
    D3D11_TEXTURE2D_DESC td{
        w, h, 1, 1, DXGI_FORMAT_NV12, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE};
    D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
    sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sv.Texture2D.MipLevels = 1;
    Bytes images[2];
    for (UINT j = 0; j < 2; j++)
    {
        auto &data = images[j];
        data.resize(w * h * 3 / 2);
        UINT seed = 42 + j;
        for (auto &v : data)
        {
            seed = seed * 1664525u + 1013904223u;
            v = BYTE(seed >> 24);
        }
        for (UINT row = height; row < h; row++)
            memcpy(data.data() + row * w, data.data() + (height - 1) * w, w);
        D3D11_SUBRESOURCE_DATA init{data.data(), w, 0};
        CHECK(dev->CreateTexture2D(&td, &init, &inputs[j]));
        sv.Format = DXGI_FORMAT_R8_UNORM;
        CHECK(dev->CreateShaderResourceView(inputs[j].Get(), &sv, &luma[j]));
        sv.Format = DXGI_FORMAT_R8G8_UNORM;
        CHECK(dev->CreateShaderResourceView(inputs[j].Get(), &sv, &chroma[j]));
    }
    sv.Format = DXGI_FORMAT_R8_UNORM;
    for (int j = 0; j < 3; ++j)
    {
        CHECK(dev->CreateTexture2D(&td, nullptr, &planes[j]));
        CHECK(dev->CreateShaderResourceView(planes[j].Get(), &sv, &half[j]));
    }
    for (UINT j = 0; j < 2; ++j)
    {
        td = {w * (2 - j),
              height * (2 - j),
              1,
              1,
              j ? DXGI_FORMAT_R8G8_UNORM : DXGI_FORMAT_R8_UNORM,
              {1, 0},
              D3D11_USAGE_DEFAULT,
              D3D11_BIND_UNORDERED_ACCESS};
        CHECK(dev->CreateTexture2D(&td, nullptr, &output[j]));
        CHECK(dev->CreateUnorderedAccessView(output[j].Get(), nullptr, &uav[j]));
        td.Usage = D3D11_USAGE_STAGING;
        td.BindFlags = 0;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        CHECK(dev->CreateTexture2D(&td, nullptr, &staging[j]));
    }
    for (int k = 0; k < 2; ++k)
        gpu.submit(k - 2, BYTE(k), gpu.prime(k));
    gpu.waitGPU();
    UINT n = w * h / 256;
    Bytes streams[] = {phase(n, 2, 0), phase(n, 0, 2), phase(n, 2, 2)};
    int mode = 0;
    ComPtr<ID3D11Buffer> model;
    D3D11_BUFFER_DESC bd{sizeof(weights), D3D11_USAGE_IMMUTABLE, D3D11_BIND_CONSTANT_BUFFER};
    D3D11_SUBRESOURCE_DATA init{weights};
    CHECK(dev->CreateBuffer(&bd, &init, &model));
    ComPtr<ID3D11Buffer> tv;
    if (broadcast)
    {
        bd.ByteWidth = sizeof(broadcastWeights);
        init.pSysMem = broadcastWeights;
        CHECK(dev->CreateBuffer(&bd, &init, &tv));
    }
    ComPtr<ID3D11Buffer> correction;
    if (adaptive)
    {
        bd.ByteWidth = sizeof(adaptiveWeights);
        init.pSysMem = adaptiveWeights;
        CHECK(dev->CreateBuffer(&bd, &init, &correction));
        ctx->CSSetConstantBuffers(1, 1, correction.GetAddressOf());
    }
    auto frame = [&](UINT index) {
        ctx->CSSetConstantBuffers(0, 1, mode == 3 ? tv.GetAddressOf() : model.GetAddressOf());
        if (!mode)
        {
            ctx->CopySubresourceRegion(gpu.pool.Get(), 0, 0, 0, 0, inputs[index].Get(), 0, nullptr);
            gpu.waitGPU();
            for (int j = 0; j < 3; ++j)
                gpu.submit(0, BYTE(j + 2), streams[j]);
            for (int j = 0; j < 3; ++j)
                ctx->CopySubresourceRegion(planes[j].Get(), 0, 0, 0, 0, gpu.pool.Get(), j + 2, nullptr);
        }
        ID3D11ShaderResourceView *src[] = {luma[index].Get(), half[0].Get(), half[1].Get(), half[2].Get(),
                                           chroma[index].Get()};
        ID3D11UnorderedAccessView *dst[] = {uav[0].Get(), uav[1].Get()};
        if (mode)
            src[1] = src[2] = src[3] = nullptr;
        ctx->CSSetShader(cs[mode].Get(), nullptr, 0);
        ctx->CSSetShaderResources(0, 5, src);
        ctx->CSSetUnorderedAccessViews(0, 2, dst, nullptr);
        ctx->Dispatch(w / 16, h / 16, 1);
        ID3D11ShaderResourceView *clear[5]{};
        ctx->CSSetShaderResources(0, 5, clear);
        gpu.waitGPU();
    };

    auto verify = [&](int index) {
        auto &data = images[index];
        UINT errors[5]{}, maxError = 0;
        for (UINT j = 0; j < 2; j++)
        {
            ctx->CopyResource(staging[j].Get(), output[j].Get());
            D3D11_MAPPED_SUBRESOURCE map{};
            CHECK(ctx->Map(staging[j].Get(), 0, D3D11_MAP_READ, 0, &map));
            auto check = [&](int phaseIndex, UINT x, UINT y, int expected) {
                int got = ((BYTE *)map.pData)[map.RowPitch * y + x];
                if (abs(got - expected) > (mode >= 2 && phaseIndex < 4 ? 1 : 0))
                {
                    if (!errors[phaseIndex]++)
                        printf("phase %d (%u,%u): %d expected %d\n", phaseIndex, x, y, got, expected);
                    maxError = std::max(maxError, UINT(abs(got - expected)));
                }
            };
            for (int y = 0; y < int(height); ++y)
                for (int x = 0; x < int(w); ++x)
                {
                    if (!j && mode >= 2)
                    {
                        if ((x % 31 == 0 || x == int(w) - 1) && (y % 31 == 0 || y == int(height) - 1))
                        {
                            int pred[4];
                            if (mode == 3)
                                reference<7, 32, 24>(data, w, height, x, y, pred, broadcastWeights);
                            else
                                reference<5, 16, 12>(data, w, height, x, y, pred, weights, mode == 4);
                            for (int i = 0; i < 4; i++)
                                check(i, 2 * x + i % 2, 2 * y + i / 2, pred[i]);
                        }
                    }
                    else if (!j)
                    {
                        constexpr int taps[] = {1, -5, 20, 20, -5, 1};
                        int hor = 0, ver = 0, diag = 0;
                        for (int k = 0; k < 6; k++)
                        {
                            int row = std::clamp(y + k - 2, 0, int(height) - 1) * w;
                            int sum = 0;
                            for (int l = 0; l < 6; ++l)
                                sum += taps[l] * data[row + std::clamp(x + l - 2, 0, int(w) - 1)];
                            if (k == 2)
                                hor = sum;
                            ver += taps[k] * data[row + x];
                            diag += taps[k] * sum; // no intermediate clipping
                        }
                        check(0, 2 * x, 2 * y, data[y * w + x]);
                        check(1, 2 * x + 1, 2 * y, std::clamp((hor + 16) >> 5, 0, 255));
                        check(2, 2 * x, 2 * y + 1, std::clamp((ver + 16) >> 5, 0, 255));
                        check(3, 2 * x + 1, 2 * y + 1, std::clamp((diag + 512) >> 10, 0, 255));
                    }
                    else
                    {
                        for (int c = 0; c < 2; ++c)
                        {
                            int sum = 0;
                            for (int dy : {0, 1})
                                for (int dx : {0, 1})
                                    sum += data[w * h + std::min((y + dy) / 2, int(height / 2) - 1) * w +
                                                2 * std::min((x + dx) / 2, int(w / 2) - 1) + c];
                            check(4, x * 2 + c, y, (sum + 2) / 4);
                        }
                    }
                }
            ctx->Unmap(staging[j].Get(), 0);
        }
        printf("input%u errors orig/H/V/D/UV %u/%u/%u/%u/%u max %u\n", index, errors[0], errors[1], errors[2],
               errors[3], errors[4], maxError);
        return maxError == 0;
    };
    if (quality)
    {
        std::string stem = (broadcast ? "b" : "q") + std::to_string(w);
        std::ifstream fi(stem + ".lr", std::ios::binary);
        std::ofstream fo(stem + (adaptive ? ".adaptive" : ".sr"), std::ios::binary);
        for (int example = 0; example < (broadcast ? (w == 1440 ? 44 : 16) : 8); example++)
        {
            auto &data = images[0];
            fi.read((char *)data.data(), w * height);
            if (!fi)
                throw E_FAIL;
            for (UINT y = height; y < h; ++y)
                memcpy(data.data() + w * y, data.data() + w * (height - 1), w);
            ctx->UpdateSubresource(inputs[0].Get(), 0, nullptr, data.data(), w, 0);
            for (int m = 1; m <= (adaptive ? 3 : 2); ++m)
            {
                mode = m + int(broadcast);
                frame(0);
                ctx->CopyResource(staging[0].Get(), output[0].Get());
                D3D11_MAPPED_SUBRESOURCE map{};
                CHECK(ctx->Map(staging[0].Get(), 0, D3D11_MAP_READ, 0, &map));
                for (UINT y = 0; y < height * 2; ++y)
                    fo.write((const char *)map.pData + map.RowPitch * y, 2 * w);
                ctx->Unmap(staging[0].Get(), 0);
                if (!fo)
                    throw E_FAIL;
            }
        }
        return true;
    }
    for (int pass = 0; pass <= (adaptive ? 2 : compare ? 1 : 0); ++pass)
    {
        mode = compare ? ((pass == (reverse ? 1 : 0)) ? 1 : (cnn ? 2 : 0)) : 0;
        if (adaptive)
            mode = reverse ? 4 - pass : 2 + pass;
        else if (broadcast)
            ++mode;
        printf("%s\n", mode == 4   ? "Adaptive"
                       : mode == 3 ? "Broadcast"
                       : mode == 1 ? "CS"
                       : mode == 2 ? "CNN"
                                   : "NVDEC");
        frame(0);
        if (!verify(0))
            return false;
        frame(1);
        if (!verify(1))
            return false;
        for (int i = 0; i < 30; ++i)
            frame(i % 2);
        std::vector<double> times;
        using Clock = std::chrono::steady_clock;
        constexpr int count = 900;
        times.reserve(count);
        for (int i = 0; i < count; ++i)
        {
            auto start = Clock::now();
            frame(i % 2);
            times.push_back(std::chrono::duration<double, std::milli>(Clock::now() - start).count());
        }
        if (!verify(1))
            return false;
        frame(0);
        if (!verify(0))
            return false;
        std::sort(times.begin(), times.end());
        double mean = std::accumulate(times.begin(), times.end(), 0.) / times.size();
        printf("%ux%u mean %.3f ms p50 %.3f p95 %.3f max %.3f fps %.2f over16.67=%zu\n", w, height, mean,
               times[count / 2 - 1], times[count * 95 / 100 - 1], times.back(), 1000 / mean,
               size_t(times.end() - std::upper_bound(times.begin(), times.end(), 1000. / 60)));
        if (compare)
        {
            constexpr int frames = 180;

            auto paced = [&](int limit) {
                auto t = Clock::now();
                for (int i = 0; i < limit; i++)
                {
                    frame(i % 2);
                    std::this_thread::sleep_until(t + std::chrono::nanoseconds((i + 1) * 1000000000LL / 60));
                }
                return limit / std::chrono::duration<double>(Clock::now() - t).count();
            };
            paced(30);
            Load load;
            double rate = paced(frames);

            printf("paced %.2f fps ", rate);
            load.report();
            if (!verify(1))
                return false;
        }
    }
    return true;
}
int main(int argc, char **argv)
try
{
    const std::string option = argc == 2 ? argv[1] : "";
    bool adaptive =
        option == "--adaptive" || option == "--adaptive-reverse" || option == "--adaptive-quality";
    bool broadcast = adaptive || option == "--broadcast" || option == "--broadcast-reverse" ||
                     option == "--broadcast-quality";
    bool quality = option == "--adaptive-quality" || option == "--broadcast-quality" ||
                   argc == 2 && !strcmp(argv[1], "--quality");
    bool cnn = broadcast || quality ||
               (argc == 2 && (!strcmp(argv[1], "--cnn") || !strcmp(argv[1], "--cnn-reverse")));
    bool reverse = option == "--adaptive-reverse" || option == "--broadcast-reverse" ||
                   (cnn && !quality && !strcmp(argv[1], "--cnn-reverse")) ||
                   argc == 2 && !strcmp(argv[1], "--reverse");
    bool compare = cnn || reverse || (argc == 2 && !strcmp(argv[1], "--compare"));
    if (argc > 1 && !compare)
        return 2;
    // Keep timer resolution identical across all benchmark phases.
    struct TimerPeriod
    {
        TimerPeriod()
        {
            CHECK(timeBeginPeriod(1));
        }
        ~TimerPeriod()
        {
            timeEndPeriod(1);
        }
    } timer;
    bool ok = true;
    const UINT sizes[][2] = {{720, 480}, {960, 540}, {1280, 720}, {1440, 1080}, {1920, 1080}, {2560, 1440}};
    for (auto &size : sizes)
        ok &= run(size[0], size[1], compare, reverse, cnn, quality, broadcast, adaptive);
    puts(ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
catch (HRESULT hr)
{
    printf("Aborted %08lX\n", hr);
    return 2;
}
