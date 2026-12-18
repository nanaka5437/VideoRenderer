// Runs the renderer's own CFrameInterpolator on raw pictures, without DirectShow.
// component.exe W H in.bgra out.rgb10   writes one R10G10B10A2 midpoint per pair of consecutive pictures
// component.exe W H in.bgra             measures GPU time instead
// Set D3D_DEBUG to fail on any message of the D3D11 debug layer.
#include "../../Source/FrameInterpolator.cpp"
#include <cstdio>
#include <fstream>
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

void save(Tex2D_t &picture, std::ofstream &out)
{
    Tex2D_t staging;
    const auto &d = picture.desc;
    CHECK(staging.Create(device, d.Format, d.Width, d.Height, Tex2D_StagingRead));
    ctx->CopyResource(staging.pTexture, picture.pTexture);
    D3D11_MAPPED_SUBRESOURCE map{};
    CHECK(ctx->Map(staging.pTexture, 0, D3D11_MAP_READ, 0, &map));
    for (UINT y = 0; y < d.Height; y++)
        out.write((char *)map.pData + y * map.RowPitch, 4 * d.Width);
    ctx->Unmap(staging.pTexture, 0);
}

void bench(CFrameInterpolator &engine, std::vector<Tex2D_t> &pictures)
{
    CComPtr<ID3D11Query> disjoint, stamps[3];
    D3D11_QUERY_DESC desc{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
    CHECK(device->CreateQuery(&desc, &disjoint));
    desc.Query = D3D11_QUERY_TIMESTAMP;
    for (auto &q : stamps)
        CHECK(device->CreateQuery(&desc, &q));
    std::vector<double> store, total;
    for (int i = 0; i < 180; i++)
    {
        Tex2D_t *result = nullptr;
        ctx->Begin(disjoint);
        ctx->End(stamps[0]);
        CHECK(engine.Store(device, ctx, pictures[i % pictures.size()], i));
        ctx->End(stamps[1]);
        if (i)
            CHECK(engine.Interpolate(ctx, &result));
        ctx->End(stamps[2]);
        ctx->End(disjoint);
        auto info = waitFor<D3D11_QUERY_DATA_TIMESTAMP_DISJOINT>(disjoint);
        if (i < 30 || info.Disjoint)
            continue;
        UINT64 t[3];
        for (int k = 0; k < 3; k++)
            t[k] = waitFor<UINT64>(stamps[k]);
        store.push_back((t[1] - t[0]) * 1000.0 / info.Frequency);
        total.push_back((t[2] - t[0]) * 1000.0 / info.Frequency);
    }
    std::sort(store.begin(), store.end());
    std::sort(total.begin(), total.end());
    printf("GPU ms: store %.3f, store + interpolate median %.3f, p95 %.3f, n %zu\n", store[store.size() / 2],
           total[total.size() / 2], total[total.size() * 95 / 100], total.size());
}

int main(int argc, char **argv)
try
{
    if (argc != 4 && argc != 5)
    {
        puts("component W H in.bgra [out.rgb10]");
        return 1;
    }
    const UINT w = atoi(argv[1]), h = atoi(argv[2]);
    const bool debug = getenv("D3D_DEBUG") != nullptr;
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    CHECK(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, debug ? D3D11_CREATE_DEVICE_DEBUG : 0, &level, 1,
                            D3D11_SDK_VERSION, &device, nullptr, &ctx));
    std::ifstream in(argv[3], std::ios::binary);
    std::vector<char> data(size_t(4) * w * h);
    CFrameInterpolator engine;
    std::vector<Tex2D_t> pictures;
    std::ofstream out;
    if (argc == 5)
        out.open(argv[4], std::ios::binary);
    int count = 0;
    while (in.read(data.data(), data.size()))
    {
        // The renderer hands over render targets, so use the same kind of texture.
        Tex2D_t picture;
        CHECK(picture.Create(device, DXGI_FORMAT_B8G8R8A8_UNORM, w, h, Tex2D_DefaultShaderRTarget));
        ctx->UpdateSubresource(picture.pTexture, 0, nullptr, data.data(), 4 * w, 0);
        if (argc == 4)
        {
            pictures.push_back(picture);
            if (pictures.size() == 16)
                break;
            continue;
        }
        CHECK(engine.Store(device, ctx, picture, count));
        if (count++)
        {
            Tex2D_t *result = nullptr;
            CHECK(engine.Interpolate(ctx, &result));
            save(*result, out);
        }
    }
    if (argc == 4)
    {
        if (pictures.empty())
            throw E_INVALIDARG;
        bench(engine, pictures);
    }
    else
        printf("%d pictures, %d midpoints\n", count, count - 1);

    // A lone picture has no midpoint, and a size change starts over.
    Tex2D_t *result = nullptr, other;
    engine.Forget();
    if (engine.HasPicture() || SUCCEEDED(engine.Interpolate(ctx, &result)) || result)
        throw E_FAIL;
    CHECK(other.Create(device, DXGI_FORMAT_R16G16B16A16_FLOAT, 426, 238, Tex2D_DefaultShaderRTarget));
    CHECK(engine.Store(device, ctx, other, 1));
    if (SUCCEEDED(engine.Interpolate(ctx, &result)) || engine.LatestTime() != 1)
        throw E_FAIL;
    CHECK(engine.Store(device, ctx, other, 2));
    CHECK(engine.Interpolate(ctx, &result));
    if (result->desc.Width != 426 || result->desc.Height != 238 || result->desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT)
        throw E_FAIL;

    CComQIPtr<ID3D11InfoQueue> messages(device);
    if (debug && messages)
    {
        const UINT64 n = messages->GetNumStoredMessages();
        printf("debug layer messages: %llu\n", n);
        for (UINT64 i = 0; i < std::min<UINT64>(n, 10); i++)
        {
            SIZE_T size = 0;
            messages->GetMessage(i, nullptr, &size);
            std::vector<char> text(size);
            auto message = (D3D11_MESSAGE *)text.data();
            if (messages->GetMessage(i, message, &size) == S_OK)
                puts(message->pDescription);
        }
        if (n)
            throw E_FAIL;
    }
    return 0;
}
catch (HRESULT hr)
{
    printf("ERROR %08lx\n", hr);
    return 2;
}
