#include "H264Probe.h"
#include <d3dcompiler.h>
#include <chrono>
#include <numeric>
#pragma comment(lib, "d3dcompiler.lib")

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
[numthreads(16,16,1)]
void main(uint3 id:SV_DispatchThreadID) {
 uint2 size;
 uvOut.GetDimensions(size.x,size.y);
 uint2 p=id.xy;
 if(any(p>=size))return;
 yOut[p*2]=src[p];
 yOut[p*2+uint2(1,0)]=hor[p];
 yOut[p*2+uint2(0,1)]=ver[p];
 yOut[p*2+1]=diag[p];
 uint2 a=p/2,b=min((p+1)/2,size/2-1);
 float2 sum=uv[a]+uv[b]+uv[uint2(a.x,b.y)]+uv[uint2(b.x,a.y)];
 uvOut[p]=floor(sum*63.75+0.5001)/255.0;
}
)";

bool run(UINT w, UINT height)
{
    const UINT h = (height + 15) & ~15u;
    H264Probe gpu(w, h, 5);
    auto &dev = gpu.dev;
    auto &ctx = gpu.ctx;
    ComPtr<ID3DBlob> code, err;
    HRESULT hr = D3DCompile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, "main", "cs_5_0", 0, 0,
                            &code, &err);
    if (err)
        puts((char *)err->GetBufferPointer());
    CHECK(hr);
    ComPtr<ID3D11ComputeShader> cs;
    CHECK(dev->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &cs));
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
    auto frame = [&](UINT index) {
        ctx->CopySubresourceRegion(gpu.pool.Get(), 0, 0, 0, 0, inputs[index].Get(), 0, nullptr);
        gpu.waitGPU();
        for (int j = 0; j < 3; ++j)
            gpu.submit(0, BYTE(j + 2), streams[j]);
        for (int j = 0; j < 3; ++j)
            ctx->CopySubresourceRegion(planes[j].Get(), 0, 0, 0, 0, gpu.pool.Get(), j + 2, nullptr);
        ID3D11ShaderResourceView *src[] = {luma[index].Get(), half[0].Get(), half[1].Get(), half[2].Get(),
                                           chroma[index].Get()};
        ID3D11UnorderedAccessView *dst[] = {uav[0].Get(), uav[1].Get()};
        ctx->CSSetShader(cs.Get(), nullptr, 0);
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
                if (got != expected)
                {
                    if (!errors[phaseIndex]++)
                        printf("phase %d (%u,%u): %d expected %d\n", phaseIndex, x, y, got, expected);
                    maxError = std::max(maxError, UINT(abs(got - expected)));
                }
            };
            for (int y = 0; y < int(height); ++y)
                for (int x = 0; x < int(w); ++x)
                {
                    if (!j)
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
    return true;
}
int main()
try
{
    bool ok = true;
    const UINT sizes[][2] = {{720, 480}, {960, 540}, {1280, 720}, {1440, 1080}, {1920, 1080}, {2560, 1440}};
    for (auto &size : sizes)
        ok &= run(size[0], size[1]);
    puts(ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
catch (HRESULT hr)
{
    printf("Aborted %08lX\n", hr);
    return 2;
}
