// Runs the renderer's own CAnime4K on raw pictures, without DirectShow.
// component.exe NETWORKS W H in.bgra out.rgba16f
//   runs these networks one after the other: 0 = Restore, 1 = RestoreSoft, 2 = Upscale, 3 = UpscaleDenoise, for example 022
//   An "x" at the end writes the result as it is for the next network, neither limited nor clipped
// component.exe
//   measures GPU time instead
// Set D3D_DEBUG to fail on any message of the D3D11 debug layer.
#include "../../Source/stdafx.h"
#include "../../Source/Helper.h"
#include "../../Source/IVideoRenderer.h"
#include "../../Source/Anime4K.h"
#include "../../Source/CnnUpscaler.h"
#include <cstdio>
#include <fstream>
#include <functional>
#include <string>
#pragma comment(lib, "d3d11.lib")

#define CHECK(call)                                                                                          \
    do                                                                                                       \
    {                                                                                                        \
        HRESULT hr_ = (call);                                                                                \
        if (hr_ != S_OK)                                                                                     \
        {                                                                                                    \
            printf("%s failed %08lx\n", #call, hr_);                                                         \
            throw hr_;                                                                                       \
        }                                                                                                    \
    } while (0)

// Referenced by DumpTexture2D() in DX11Helper.cpp, unused here.
HRESULT SaveToBMP(BYTE *, const UINT, const UINT, const UINT, const UINT, const wchar_t *)
{
    return E_NOTIMPL;
}

CComPtr<ID3D11Device> device;
CComPtr<ID3D11DeviceContext> ctx;

template <class T> T waitFor(ID3D11Query *query)
{
    T value{};
    HRESULT hr;
    while ((hr = ctx->GetData(query, &value, sizeof(value), 0)) == S_FALSE)
        SwitchToThread();
    CHECK(hr);
    return value;
}

Tex2D_t load(const std::vector<char> &data, DXGI_FORMAT format, UINT w, UINT h)
{
    Tex2D_t picture;
    CHECK(picture.Create(device, format, w, h, Tex2D_DefaultShader));
    ctx->UpdateSubresource(picture.pTexture, 0, nullptr, data.data(), 4 * w, 0);
    return picture;
}

void save(const Tex2D_t &picture, const char *path)
{
    Tex2D_t staging;
    const auto &d = picture.desc;
    CHECK(staging.Create(device, d.Format, d.Width, d.Height, Tex2D_StagingRead));
    ctx->CopyResource(staging.pTexture, picture.pTexture);
    D3D11_MAPPED_SUBRESOURCE map{};
    CHECK(ctx->Map(staging.pTexture, 0, D3D11_MAP_READ, 0, &map));
    std::ofstream out(path, std::ios::binary);
    for (UINT y = 0; y < d.Height; y++)
        out.write((char *)map.pData + y * map.RowPitch, 8 * d.Width);
    ctx->Unmap(staging.pTexture, 0);
    if (!out)
        throw E_FAIL;
}

// Always keeps several pictures in flight. The GPU lowers its clock if it has to wait for the next one, and then the times say nothing.
double measure(const std::function<void()> &run, double &p95)
{
    struct
    {
        CComPtr<ID3D11Query> disjoint, begin, end;
    } queries[4];
    for (auto &q : queries)
    {
        D3D11_QUERY_DESC desc{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
        CHECK(device->CreateQuery(&desc, &q.disjoint));
        desc.Query = D3D11_QUERY_TIMESTAMP;
        CHECK(device->CreateQuery(&desc, &q.begin));
        CHECK(device->CreateQuery(&desc, &q.end));
    }
    std::vector<double> times;
    const ULONGLONG start = GetTickCount64();
    for (int i = 0; GetTickCount64() < start + 2000; i++)
    {
        auto &q = queries[i % std::size(queries)];
        if (i >= (int)std::size(queries))
        {
            const auto info = waitFor<D3D11_QUERY_DATA_TIMESTAMP_DISJOINT>(q.disjoint);
            const auto t0 = waitFor<UINT64>(q.begin), t1 = waitFor<UINT64>(q.end);
            if (GetTickCount64() > start + 1000 && !info.Disjoint)
                times.push_back((t1 - t0) * 1000.0 / info.Frequency);
        }
        ctx->Begin(q.disjoint);
        ctx->End(q.begin);
        run();
        ctx->End(q.end);
        ctx->End(q.disjoint);
        ctx->Flush();
    }
    if (times.empty())
        throw E_FAIL;
    std::sort(times.begin(), times.end());
    p95 = times[times.size() * 95 / 100];
    return times[times.size() / 2];
}

void bench()
{
    puts("GPU ms under full load, median (p95) of one second\n"
         "size       restore        upscale        denoise        second x2      CNN Broadcast (without combining)");
    for (auto [w, h] : {std::pair{720u, 480u}, {1280u, 720u}, {1440u, 1080u}, {1920u, 1080u}})
    {
        std::vector<char> noise(4 * w * h);
        for (auto &value : noise)
            value = (char)rand();
        const Tex2D_t picture = load(noise, DXGI_FORMAT_B8G8R8A8_UNORM, w, h);
        CAnime4K engines[2];
        CCnnUpscaler cnn;
        Tex2D_t *restored = nullptr, *result = nullptr, *second = nullptr;
        double p95[5];
        const double restore = measure([&] { CHECK(engines[0].Run(device, ctx, CAnime4K::Restore, false, picture, &restored)); }, p95[0]);
        const double upscale = measure([&] { CHECK(engines[0].Run(device, ctx, CAnime4K::Upscale, true, *restored, &result)); }, p95[1]);
        const double denoise = measure([&] { CHECK(engines[0].Run(device, ctx, CAnime4K::UpscaleDenoise, true, picture, &result)); }, p95[2]);
        const double again = measure([&] { CHECK(engines[1].Run(device, ctx, CAnime4K::Upscale, true, *result, &second)); }, p95[3]);
        const double broadcast = measure(
            [&] {
                CHECK(cnn.Bind(device, ctx, UPSCALE_CnnBroadcast, picture.pShaderResource, w, h));
                cnn.Unbind(ctx);
            },
            p95[4]);
        printf("%4ux%-4u %6.2f (%5.2f) %6.2f (%5.2f) %6.2f (%5.2f) %6.2f (%5.2f) %6.2f (%5.2f)\n", w, h, restore, p95[0], upscale, p95[1],
               denoise, p95[2], again, p95[3], broadcast, p95[4]);
    }
}

int main(int argc, char **argv)
try
{
    const bool debug = getenv("D3D_DEBUG");
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    CHECK(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, debug ? D3D11_CREATE_DEVICE_DEBUG : 0, &level, 1, D3D11_SDK_VERSION,
                            &device, nullptr, &ctx));
    if (argc == 1)
    {
        bench();
        return 0;
    }
    if (argc != 6)
    {
        puts("component [NETWORKS W H in out]");
        return 1;
    }
    const UINT w = atoi(argv[2]), h = atoi(argv[3]);
    std::ifstream in(argv[4], std::ios::binary);
    const std::vector<char> data((std::istreambuf_iterator<char>(in)), {});
    if (!w || !h || data.size() != 4 * w * h)
        throw E_INVALIDARG;
    Tex2D_t picture = load(data, DXGI_FORMAT_B8G8R8A8_UNORM, w, h);
    CAnime4K engines[2];
    Tex2D_t *result = &picture;
    for (const char *network = argv[1]; *network && *network != 'x'; network++)
    {
        if (*network < '0' || *network >= '0' + CAnime4K::NETWORKS)
            throw E_INVALIDARG;
        CHECK(engines[result->desc.Width != w].Run(device, ctx, (CAnime4K::Network)(*network - '0'), !network[1], *result, &result));
    }
    save(*result, argv[5]);
    if (debug)
    {
        CComQIPtr<ID3D11InfoQueue> queue(device);
        if (!queue)
            throw E_NOINTERFACE;
        for (UINT64 i = 0; i < queue->GetNumStoredMessages(); i++)
        {
            SIZE_T size = 0;
            queue->GetMessage(i, nullptr, &size);
            std::vector<char> message(size);
            queue->GetMessage(i, (D3D11_MESSAGE *)message.data(), &size);
            puts(((D3D11_MESSAGE *)message.data())->pDescription);
        }
        if (queue->GetNumStoredMessages())
            return 1;
    }
    return 0;
}
catch (HRESULT hr)
{
    printf("failed %08lx\n", hr);
    return 1;
}
