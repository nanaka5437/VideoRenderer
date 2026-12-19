// Runs the renderer's own CFrameInterpolator on raw pictures, without DirectShow.
// component.exe W H in.bgra out.rgb10 [position ...]
//   writes R10G10B10A2 pictures at these positions (0 to 1, default 0.5) between every two consecutive pictures
// component.exe W H in.bgra
//   measures GPU time instead
// With "pq" before W the input is R10G10B10A2 with PQ transfer function. "light" before that selects the search for slow GPUs.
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

// The pictures shown for some pairs of display and source rate, as fraction and as positions of the first ones.
void checkSchedule()
{
    const struct
    {
        double refresh, rate;
        int num, den; // 0: nothing to add
    } cases[] = {{59.997, 24 / 1.001, 5, 2}, {60, 24 / 1.001, 5, 2},  {60, 24, 5, 2},         {60 / 1.001, 24, 5, 2},
                 {59.997, 30 / 1.001, 2, 1}, {60, 25, 12, 5},         {60, 50, 6, 5},         {59.94, 60, 0, 0},
                 {60, 60 / 1.001, 0, 0},     {50, 60, 0, 0},          {48, 24 / 1.001, 2, 1}, {50, 25, 2, 1},
                 {50, 30 / 1.001, 5, 3},     {72, 24, 3, 1},          {75, 25, 3, 1},         {120, 24 / 1.001, 5, 2},
                 {120, 60 / 1.001, 2, 1},    {144, 24 / 1.001, 3, 1}, {240, 30, 2, 1},        {0, 24, 0, 0}};
    for (auto &c : cases)
    {
        CInterpolationSchedule s;
        bool ok = s.SetRates(c.refresh, c.rate) == (c.num != 0);
        if (c.num)
        {
            // The pictures have to be evenly spaced, some of them are source pictures.
            const int frames = 60 * c.den;
            ok &= s.Num() == c.num && s.Den() == c.den && s.Next() == c.den;
            int shown = 0, source = 0;
            for (int frame = 0; frame < frames; frame++)
            {
                for (int position = s.Next(); position <= s.Num(); position += s.Den())
                {
                    ok &= frame * s.Num() + position == ++shown * s.Den();
                    source += position == s.Num();
                }
                s.Advance();
            }
            ok &= shown == 60 * c.num && source == 60;
        }
        if (!ok)
        {
            printf("%g Hz, %g fps: wrong schedule %d/%d\n", c.refresh, c.rate, s.Num(), s.Den());
            throw E_FAIL;
        }
    }

    // The measured rate of a file with time stamps in whole milliseconds settles on the simple fraction and stays there.
    CInterpolationSchedule s;
    for (int n = 1; n < 400; n++)
    {
        const double time = std::round(n * 1001 / 24.) - std::round(std::max(0, n - 300) * 1001 / 24.);
        s.SetRates(59.997, 1000 * std::min(n, 300) / time);
        if (n >= 30 && (s.Num() != 5 || s.Den() != 2))
        {
            printf("%d frames: wrong schedule %d/%d\n", n, s.Num(), s.Den());
            throw E_FAIL;
        }
    }
}

// The lighter search is used if pictures get lost because of the GPU, and until it is clearly faster.
void checkEffort()
{
    CSearchEffort e;
    const struct
    {
        const char *name;
        double load;
        int lost, decisions; // one of "lost" source pictures without generated ones, 0: none
        bool light;
    } steps[] = {{"fast", .07, 0, 4, false},        {"fast, but disturbed", .07, 3, 4, false}, {"slow, but in time", .9, 0, 4, false},
                 {"slow", .5, 10, 1, true},         {"faster with the lighter search", .3, 0, 4, true},
                 {"fast again", .1, 0, 1, false},   {"nothing measured", -1, 1, 4, false},     {"slow again", .4, 30, 1, true},
                 {"no new measurements", -1, 1, 4, true}};
    for (auto &s : steps)
    {
        for (int i = 0; i < s.decisions * EFFORT_PICTURES; i++)
            if (s.lost && i % s.lost == 0)
                e.Lost();
            else if (s.load >= 0)
                e.Add(s.load);
        if (e.Light() != s.light)
        {
            printf("%s: wrong search\n", s.name);
            throw E_FAIL;
        }
    }
    e = {};
    for (int i = 0; i < 400; i++) // a single long delay among short times
        i % 50 ? e.Add(.07) : i % 100 ? e.Add(50) : e.Lost();
    if (e.Light())
        throw E_FAIL;
}

void bench(CFrameInterpolator &engine, std::vector<Tex2D_t> &pictures, bool pq)
{
    CComPtr<ID3D11Query> disjoint, stamps[4];
    D3D11_QUERY_DESC desc{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
    CHECK(device->CreateQuery(&desc, &disjoint));
    desc.Query = D3D11_QUERY_TIMESTAMP;
    for (auto &q : stamps)
        CHECK(device->CreateQuery(&desc, &q));
    std::vector<double> store, total, next;
    for (int i = 0; i < 180; i++)
    {
        Tex2D_t *result = nullptr;
        ctx->Begin(disjoint);
        ctx->End(stamps[0]);
        CHECK(engine.Store(device, ctx, pictures[i % pictures.size()], i, pq));
        ctx->End(stamps[1]);
        if (i)
            CHECK(engine.Interpolate(ctx, 0.4f, &result));
        ctx->End(stamps[2]);
        if (i)
            CHECK(engine.Interpolate(ctx, 0.8f, &result));
        ctx->End(stamps[3]);
        ctx->End(disjoint);
        auto info = waitFor<D3D11_QUERY_DATA_TIMESTAMP_DISJOINT>(disjoint);
        if (i < 30 || info.Disjoint)
            continue;
        UINT64 t[4];
        for (int k = 0; k < 4; k++)
            t[k] = waitFor<UINT64>(stamps[k]);
        store.push_back((t[1] - t[0]) * 1000.0 / info.Frequency);
        total.push_back((t[2] - t[0]) * 1000.0 / info.Frequency);
        next.push_back((t[3] - t[2]) * 1000.0 / info.Frequency);
    }
    std::sort(next.begin(), next.end());
    std::sort(store.begin(), store.end());
    std::sort(total.begin(), total.end());
    printf("GPU ms: store %.3f, store + interpolate median %.3f, p95 %.3f, second position %.3f, n %zu\n", store[store.size() / 2],
           total[total.size() / 2], total[total.size() * 95 / 100], next[next.size() / 2], total.size());
}

int main(int argc, char **argv)
try
{
    const bool light = argc > 1 && !strcmp(argv[1], "light");
    if (light)
        argc--, argv++;
    const bool pq = argc > 1 && !strcmp(argv[1], "pq");
    if (pq)
        argc--, argv++;
    if (argc < 4)
    {
        puts("component [light] [pq] W H in [out.rgb10 [position ...]]");
        return 1;
    }
    checkSchedule();
    checkEffort();
    std::vector<float> positions;
    for (int i = 5; i < argc; i++)
        positions.push_back((float)atof(argv[i]));
    if (positions.empty())
        positions.push_back(0.5f);
    const UINT w = atoi(argv[1]), h = atoi(argv[2]);
    const bool debug = getenv("D3D_DEBUG") != nullptr;
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    CHECK(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, debug ? D3D11_CREATE_DEVICE_DEBUG : 0, &level, 1,
                            D3D11_SDK_VERSION, &device, nullptr, &ctx));
    std::ifstream in(argv[3], std::ios::binary);
    std::vector<char> data(size_t(4) * w * h);
    CFrameInterpolator engine;
    engine.SetLight(light);
    std::vector<Tex2D_t> pictures;
    std::ofstream out;
    if (argc > 4)
        out.open(argv[4], std::ios::binary);
    int count = 0;
    while (in.read(data.data(), data.size()))
    {
        // The renderer hands over render targets, so use the same kind of texture.
        Tex2D_t picture;
        CHECK(picture.Create(device, pq ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM, w, h, Tex2D_DefaultShaderRTarget));
        ctx->UpdateSubresource(picture.pTexture, 0, nullptr, data.data(), 4 * w, 0);
        if (argc == 4)
        {
            pictures.push_back(picture);
            if (pictures.size() == 16)
                break;
            continue;
        }
        CHECK(engine.Store(device, ctx, picture, count, pq));
        if (count++)
        {
            for (float position : positions)
            {
                Tex2D_t *result = nullptr;
                CHECK(engine.Interpolate(ctx, position, &result));
                save(*result, out);
            }
        }
    }
    if (argc == 4)
    {
        if (pictures.empty())
            throw E_INVALIDARG;
        bench(engine, pictures, pq);
    }
    else
        printf("%d pictures, %d interpolated\n", count, int((count - 1) * positions.size()));

    // The renderer reads these times while it goes on, here the GPU has finished.
    double time = 0, sum = 0;
    int times = 0;
    for (; engine.ReadTime(ctx, time); times++)
        sum += time;
    if (argc == 4 || count > 4)
    {
        if (!times || sum <= 0 || sum > 1000 * times)
            throw E_FAIL;
        printf("%d search times, mean %.3f ms\n", times, sum / times);
    }

    // Nothing can be interpolated with a lone picture, and a change of the size or the transfer function starts over.
    Tex2D_t *result = nullptr, other;
    engine.Forget();
    if (engine.HasPicture() || SUCCEEDED(engine.Interpolate(ctx, 0.5f, &result)) || result)
        throw E_FAIL;
    CHECK(other.Create(device, DXGI_FORMAT_R16G16B16A16_FLOAT, 426, 238, Tex2D_DefaultShaderRTarget));
    CHECK(engine.Store(device, ctx, other, 1, pq));
    if (SUCCEEDED(engine.Interpolate(ctx, 0.5f, &result)) || engine.LatestTime() != 1)
        throw E_FAIL;
    CHECK(engine.Store(device, ctx, other, 2, !pq));
    if (SUCCEEDED(engine.Interpolate(ctx, 0.5f, &result)))
        throw E_FAIL;
    CHECK(engine.Store(device, ctx, other, 3, !pq));
    CHECK(engine.Interpolate(ctx, 0.5f, &result));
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
