#define NOMINMAX
#include <bit>
#ifdef MEASURE_OFA
#include <nvml.h>
#pragma comment(lib, "nvml.lib")
#endif
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <vector>
#include <string>
#include <cmath>
#include <stdexcept>
#include <mmsystem.h>
#include <pdh.h>
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "d3dcompiler.lib")
using Microsoft::WRL::ComPtr;
using Bytes = std::vector<BYTE>;
using Clock = std::chrono::steady_clock;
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
    double ofa = 0;
    int samples = 0;
#ifdef MEASURE_OFA
    nvmlDevice_t card{};
    bool initialized = false;
#endif
    void sample()
    {
#ifdef MEASURE_OFA
        unsigned value, period;
        if (card && nvmlDeviceGetOfaUtilization(card, &value, &period) == NVML_SUCCESS)
        {
            ofa += value;
            samples++;
        }
#endif
    }
    Load()
    {
#ifdef MEASURE_OFA
        initialized = nvmlInit_v2() == NVML_SUCCESS;
        if (initialized)
            nvmlDeviceGetHandleByIndex_v2(0, &card);
#endif
        CHECK(PdhOpenQueryW(nullptr, 0, &query));
        CHECK(PdhAddEnglishCounterW(query, L"\\GPU Engine(*)\\Utilization Percentage", 0, &counter));
        CHECK(PdhCollectQueryData(query));
    }
    ~Load()
    {
        PdhCloseQuery(query);
#ifdef MEASURE_OFA
        if (initialized)
            nvmlShutdown();
#endif
    }
    void report(FILE *gpu)
    {
        CHECK(PdhCollectQueryData(query));
        DWORD bytes = 0, count = 0;
        if (PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &bytes, &count, nullptr) != PDH_MORE_DATA)
            throw E_FAIL;
        Bytes data(bytes);
        auto items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W *>(data.data());
        CHECK(PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &bytes, &count, items));
        auto prefix = L"pid_" + std::to_wstring(GetCurrentProcessId()) + L"_";
        double graphics = 0, decode = 0, copy = 0, other = 0, optical = 0;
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
            else if (name.find(L"engtype_OFA") != std::wstring::npos)
                optical += v;
            else if (v > 0)
            {
                other += v;
                printf("other %ls %.3f\n", name.c_str(), v);
            }
        }
        fprintf(gpu, "%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%d\n", graphics, decode, copy, other, optical,
                samples ? ofa / samples : -1, samples);
    }
};

static ComPtr<ID3D11Device> device;
static ComPtr<ID3D11DeviceContext> ctx;
using Shader = ComPtr<ID3D11ComputeShader>;
using Query = ComPtr<ID3D11Query>;
static bool temporal = false, regional = false;
static Shader regions, follow;
static bool tracking = false;
static const char *inputRate = "30";
static Shader detect, down, first, searchCS, mid, synth;

Shader compile(const char *entry, bool coarse = false)
{
    ComPtr<ID3DBlob> code, errors;
    D3D_SHADER_MACRO defs[8]{};
    int n = 0;
    if (coarse)
        defs[n++] = {"FIRST", "1"};
    if (std::string(entry) == "unpackFlow")
        defs[n++] = {"UNPACK_FLOW", "1"};
#if defined(ADAPTIVE_STRONG)
    defs[n++] = {"ADAPTIVE_STRONG", "1"};
#endif
#if defined(ADAPTIVE) || defined(ADAPTIVE_STRONG)
    defs[n++] = {"ADAPTIVE", "1"};
#endif
    if (tracking)
        defs[n++] = {"TRACKING", "1"};
    if (regional)
        defs[n++] = {"REGIONAL", "1"};
    if (temporal)
    {
        defs[n++] = {"TEMPORAL", "1"};
        defs[n++] = {"INPUT_RATE", inputRate};
    }
    HRESULT hr = D3DCompileFromFile(L"memc.hlsl", defs, nullptr, entry, "cs_5_0",
                                    D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
    if (errors)
        fprintf(stderr, "%s", (const char *)errors->GetBufferPointer());
    CHECK(hr);
    Shader sh;
    CHECK(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &sh));
    return sh;
}

struct Tex
{
    ComPtr<ID3D11Texture2D> data;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11UnorderedAccessView> uav;
    void make(UINT w, UINT h, DXGI_FORMAT fmt, bool output = true)
    {
        D3D11_TEXTURE2D_DESC desc{w, h, 1, 1, fmt, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE};
        if (output)
            desc.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;
        CHECK(device->CreateTexture2D(&desc, nullptr, &data));
        CHECK(device->CreateShaderResourceView(data.Get(), nullptr, &srv));
        if (output)
            CHECK(device->CreateUnorderedAccessView(data.Get(), nullptr, &uav));
    }
    void save(std::ostream &os, UINT pitch, UINT rows)
    {
        D3D11_TEXTURE2D_DESC desc;
        data->GetDesc(&desc);
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> staging;
        CHECK(device->CreateTexture2D(&desc, nullptr, &staging));
        ctx->CopyResource(staging.Get(), data.Get());
        D3D11_MAPPED_SUBRESOURCE map;
        CHECK(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map));
        for (UINT row = 0; row < rows; ++row)
            os.write((const char *)map.pData + row * map.RowPitch, pitch);
        ctx->Unmap(staging.Get(), 0);
        if (!os)
            throw E_FAIL;
    }
};
struct Frame
{
    Tex y, uv;
    void make(UINT w, UINT h, bool output = false)
    {
        y.make(w, h, DXGI_FORMAT_R8_UNORM, output);
        uv.make(w / 2, h / 2, DXGI_FORMAT_R8G8_UNORM, output);
    }
    void upload(const BYTE *p, UINT w, UINT h)
    {
        ctx->UpdateSubresource(y.data.Get(), 0, nullptr, p, w, 0);
        ctx->UpdateSubresource(uv.data.Get(), 0, nullptr, p + w * h, w, 0);
    }
};
struct Pair
{
    Frame a, b;
};
using SR = ID3D11ShaderResourceView *;
using UA = ID3D11UnorderedAccessView *;
void dispatch(const Shader &cs, UINT x, UINT y, const Tex &a, const Tex &b, Tex *flow, Tex *o, Tex *p, Tex *f,
              Pair *pair = nullptr, Tex *uv = nullptr, Tex *cut = nullptr)
{
    SR in[] = {a.srv.Get(),
               b.srv.Get(),
               flow ? flow->srv.Get() : nullptr,
               pair ? pair->a.uv.srv.Get() : nullptr,
               pair ? pair->b.uv.srv.Get() : nullptr,
               cut ? cut->srv.Get() : nullptr};
    UA out[] = {o ? o->uav.Get() : nullptr, p ? p->uav.Get() : nullptr, f ? f->uav.Get() : nullptr,
                uv ? uv->uav.Get() : nullptr};
    ctx->CSSetShader(cs.Get(), nullptr, 0);
    ctx->CSSetShaderResources(0, 6, in);
    ctx->CSSetUnorderedAccessViews(0, 4, out, nullptr);
    ctx->Dispatch(x, y, 1);
    SR clear[6]{};
    UA empty[4]{};
    ctx->CSSetUnorderedAccessViews(0, 4, empty, nullptr);
    ctx->CSSetShaderResources(0, 6, clear);
}
UINT divUp(UINT n, UINT d)
{
    return (n + d - 1) / d;
}
#ifdef USE_NVOF
#include "OpticalFlow.h"
#endif
struct Interpolator
{
#ifdef USE_NVOF
    OpticalFlow of;
#endif
    struct Level
    {
        UINT w, h;
        Tex a, b, mv;
    } levels[4];
    Tex middle, cut, previous, history, next;
    Tex tracks, updated;
    UINT columns = 1, rows = 1;
    void saveTrace(std::ostream &out)
    {
        if (tracking)
        {
            D3D11_TEXTURE2D_DESC d;
            tracks.data->GetDesc(&d);
            tracks.save(out, 8 * d.Width, d.Height / 3);
        }
        else
            history.save(out, 16 * columns, rows);
    }
    void reset()
    {
        if (!temporal)
            return;
        const float zeros[4]{};
        if (tracking)
            ctx->ClearUnorderedAccessViewFloat(tracks.uav.Get(), zeros);
        ctx->ClearUnorderedAccessViewFloat(history.uav.Get(), zeros);
        ctx->ClearUnorderedAccessViewFloat(previous.uav.Get(), zeros);
    }
    Frame result;
    Interpolator(UINT w, UINT h)
    {
#ifdef USE_NVOF
        of.init(w, h);
#endif
        result.make(w, h, true);
        cut.make(1, 1, DXGI_FORMAT_R8_UNORM);
        middle.make(divUp(w, 8), divUp(h, 8), DXGI_FORMAT_R16G16B16A16_FLOAT);
        if (temporal)
        {
            if (tracking)
            {
                tracks.make(divUp(w, 8), 3 * divUp(h, 8), DXGI_FORMAT_R16G16B16A16_FLOAT);
                updated.make(divUp(w, 8), 3 * divUp(h, 8), DXGI_FORMAT_R16G16B16A16_FLOAT);
            }
            previous.make(divUp(w, 8), divUp(h, 8), DXGI_FORMAT_R16G16B16A16_FLOAT);
            if (regional)
            {
                columns += divUp(w, 64);
                rows = divUp(h, 64);
            }
            history.make(columns, rows * 11, DXGI_FORMAT_R32G32B32A32_FLOAT);
            next.make(columns, rows * 11, DXGI_FORMAT_R32G32B32A32_FLOAT);
            reset();
        }
        for (auto &l : levels)
        {
            l.w = w;
            l.h = h;
            if (&l != levels)
            {
                l.a.make(w, h, DXGI_FORMAT_R8_UNORM);
                l.b.make(w, h, DXGI_FORMAT_R8_UNORM);
            }
            l.mv.make(divUp(w, 8), divUp(h, 8), DXGI_FORMAT_R16G16B16A16_FLOAT);
            w = divUp(w, 2);
            h = divUp(h, 2);
        }
    }
    void run(Pair &pair)
    {
        auto &full = levels[0];
        full.a.srv = pair.a.y.srv;
        full.b.srv = pair.b.y.srv;
        for (int i = 1; i <= 3; ++i)
        {
            auto &l = levels[i];
            auto &prev = levels[i - 1];
            dispatch(down, divUp(l.w, 16), divUp(l.h, 16), prev.a, prev.b, nullptr, &l.a, &l.b, nullptr);
        }
        if (temporal)
        {
            ctx->CSSetShaderResources(6, 1, history.srv.GetAddressOf());
            ctx->CSSetUnorderedAccessViews(4, 1, next.uav.GetAddressOf(), nullptr);
        }
        dispatch(detect, 1, 1, levels[3].a, levels[3].b, nullptr, &cut, nullptr, nullptr);
        if (regional)
            dispatch(regions, columns - 1, rows, levels[2].a, levels[2].b, nullptr, nullptr, nullptr, nullptr,
                     nullptr, nullptr, &cut);
#ifdef USE_NVOF
        of.run(full.a, full.b, full.mv);
#else
        for (int i = 3; i >= 0; --i)
        {
            auto &l = levels[i];
            dispatch(i == 3 ? first : searchCS, divUp(l.w, 8), divUp(l.h, 8), l.a, l.b,
                     i == 3 ? nullptr : &levels[i + 1].mv, nullptr, nullptr, &l.mv);
        }
#endif
        if (temporal)
        {
            UA empty = nullptr;
            ctx->CSSetUnorderedAccessViews(4, 1, &empty, nullptr);
            std::swap(history, next);
            SR views[] = {history.srv.Get(), previous.srv.Get()};
            ctx->CSSetShaderResources(6, 2, views);
        }
        if (tracking)
        {
            ctx->CSSetShaderResources(8, 1, tracks.srv.GetAddressOf());
            ctx->CSSetUnorderedAccessViews(5, 1, updated.uav.GetAddressOf(), nullptr);
            dispatch(follow, divUp(full.w, 64), divUp(full.h, 64), full.a, full.b, &full.mv, nullptr, nullptr,
                     nullptr, nullptr, nullptr, &cut);
            UA empty = nullptr;
            ctx->CSSetUnorderedAccessViews(5, 1, &empty, nullptr);
            std::swap(tracks, updated);
            ctx->CSSetShaderResources(8, 1, tracks.srv.GetAddressOf());
        }
        dispatch(mid, divUp(full.w, 8), divUp(full.h, 8), full.a, full.b, &full.mv, nullptr, nullptr,
                 &middle);
        dispatch(synth, divUp(full.w, 16), divUp(full.h, 16), full.a, full.b, &middle, &result.y, nullptr,
                 nullptr, &pair, &result.uv, &cut);
        if (temporal)
        {
            SR empty[3]{};
            ctx->CSSetShaderResources(6, 3, empty);
            std::swap(middle, previous);
        }
    }
};
Query query(D3D11_QUERY kind)
{
    Query q;
    D3D11_QUERY_DESC desc{kind, 0};
    CHECK(device->CreateQuery(&desc, &q));
    return q;
}
template <class T> T waitFor(Query &q)
{
    T value{};
    HRESULT hr;
    auto limit = Clock::now() + std::chrono::seconds(20);
    while ((hr = ctx->GetData(q.Get(), &value, sizeof(value), 0)) == S_FALSE)
    {
        if (Clock::now() > limit)
            throw E_FAIL;
        SwitchToThread();
    }
    CHECK(hr);
    return value;
}
void test(UINT w, UINT h, FILE *csv, bool bench)
{
    std::string name = std::to_string(w);
    std::ifstream input(name + ".pair", std::ios::binary | std::ios::ate);
    size_t size = w * h * 3;
    if (!input || input.tellg() <= 0 || size_t(input.tellg()) % size)
        throw E_INVALIDARG;
    int count = int(size_t(input.tellg()) / size);
    input.seekg(0);
    std::ofstream output(name + ".mid", std::ios::binary);
    Interpolator engine(w, h);
    std::vector<Pair> frames(std::min(18, count));
    Bytes data(size);
    for (int i = 0; i < count; i++)
    {
        if (!input.read((char *)data.data(), size))
            throw E_FAIL;
        auto &p = frames[i % frames.size()];
        if (i < int(frames.size()))
        {
            p.a.make(w, h);
            p.b.make(w, h);
        }
        p.a.upload(data.data(), w, h);
        p.b.upload(data.data() + size / 2, w, h);
        engine.run(p);
        engine.result.y.save(output, w, h);
        engine.result.uv.save(output, w, h / 2);
    }
    printf("%ux%u: %d interpolated pictures\n", w, h, count);
    if (!bench)
        return;
    // Only 29.97 -> 59.94 pairs in the paced workload, resident before timing.
    input.clear();
    input.seekg(0);
    if (count != 36)
        throw E_INVALIDARG;
    for (auto &p : frames)
    {
        if (!input.read((char *)data.data(), size))
            throw E_FAIL;
        p.a.upload(data.data(), w, h);
        p.b.upload(data.data() + size / 2, w, h);
        input.seekg(size, std::ios::cur);
    }
    Query done = query(D3D11_QUERY_EVENT), disjoint = query(D3D11_QUERY_TIMESTAMP_DISJOINT);
    auto barrier = [&]() {
        ctx->End(done.Get());
        waitFor<BOOL>(done);
    };
    auto render = [&](int n) { engine.run(frames[n % frames.size()]); };
    for (int i = 0; i < 24; i++)
        render(i);
    barrier();
    std::vector<double> times;
    const int batch = 6;
    Query stamps[batch + 1];
    for (auto &q : stamps)
        q = query(D3D11_QUERY_TIMESTAMP);
    for (int k = 0; k < 20; k++)
    {
        ctx->Begin(disjoint.Get());
        ctx->End(stamps[0].Get());
        for (int i = 0; i < batch; i++)
        {
            render(batch * k + i);
            ctx->End(stamps[i + 1].Get());
        }
        ctx->End(disjoint.Get());
        auto info = waitFor<D3D11_QUERY_DATA_TIMESTAMP_DISJOINT>(disjoint);
        if (info.Disjoint || !info.Frequency)
            continue;
        UINT64 last = waitFor<UINT64>(stamps[0]);
        for (int i = 1; i <= batch; i++)
        {
            auto now = waitFor<UINT64>(stamps[i]);
            times.push_back((now - last) * 1000.0 / info.Frequency);
            last = now;
        }
    }
    if (times.size() < 60)
        throw E_FAIL;
    std::sort(times.begin(), times.end());
    for (int trial = 0; trial < 3; trial++)
    {
        Load load;
        auto start = Clock::now();
        int misses = 0;
        std::vector<double> latency;
        const int n = 90;
        for (int i = 0; i < n; i++)
        {
            auto deadline = start + std::chrono::microseconds(1001000LL * (i + 1) / 30);
            auto t = Clock::now();
            render(i);
            barrier();
            latency.push_back(std::chrono::duration<double, std::milli>(Clock::now() - t).count());
            if (i >= 29 && i % 6 == 5)
                load.sample();
            if (Clock::now() > deadline)
                misses++;
            std::this_thread::sleep_until(deadline);
        }
        double wall = std::chrono::duration<double>(Clock::now() - start).count();
        fprintf(csv, "%u,%u,%d,%zu,%.5f,%.5f,%.4f,%d,", w, h, trial + 1, times.size(),
                times[times.size() / 2], times[(times.size() * 95 - 1) / 100], n / wall, misses);
        std::sort(latency.begin(), latency.end());
        fprintf(csv, "%.5f,%.5f,", latency[n / 2], latency[(n * 95 - 1) / 100]);
        load.report(csv);
        fflush(csv);
    }
}
// Consecutive, independent clips. Keep withheld pictures off the GPU.
void sequences()
{
    const std::string prefix = tracking   ? "tracked"
                               : regional ? "regional"
                               : temporal ? "temporal"
                                          : "adaptive";
    const bool native = std::string(inputRate) == "60";
    if (temporal && !native && std::string(inputRate) != "30")
        throw E_INVALIDARG;
    const bool extended = GetFileAttributesW(L"long.seq") != INVALID_FILE_ATTRIBUTES;
    const std::string label = native ? (tracking   ? "tracked-native"
                                        : regional ? "regional-native"
                                                   : "native")
                                     : prefix;
    std::ofstream trace;
    if (temporal)
        trace.open(label + ".bin", std::ios::binary);
    FILE *csv = fopen((label + ".csv").c_str(), "w");
    if (!csv)
        throw E_FAIL;
    fprintf(
        csv,
        "width,height,trial,median,p95,misses,gpu3d,decode,copy,other,ofa_process,ofa_device,ofa_samples\n");
    for (auto [w, h] : std::vector<std::pair<UINT, UINT>>{{720, 480},
                                                          {960, 540},
                                                          {1280, 720},
                                                          {1440, 1080},
                                                          {1920, 1080},
                                                          {2560, 1440},
                                                          {3840, 2160},
                                                          {0, 0}})
    {
        const bool longer = w == 0;
        if (longer)
        {
            if (!extended)
                break;
            w = 1440;
            h = 1080;
        }
        if (native && !longer)
            continue;
        const std::string key = longer ? "long" : std::to_string(w);
        const int n = longer ? 90 : 30;
        const size_t bytes = size_t(w) * h * 3 / 2;
        std::ifstream in(key + ".seq", std::ios::binary);
        std::ofstream out;
        if (!native)
            out.open(prefix + key + ".y", std::ios::binary);
        Interpolator engine(w, h);
        Bytes data(bytes);
        std::vector<Frame> inputs;
        for (int clip = 0; clip < 6; ++clip)
        {
            engine.reset();
            Pair pair;
            for (int i = 0; i <= 2 * n; i++)
            {
                if (!native && (i % 2))
                {
                    in.seekg(bytes, std::ios::cur);
                    continue;
                }
                if (!in.read((char *)data.data(), bytes))
                    throw E_FAIL;
                Frame frame;
                frame.make(w, h);
                frame.upload(data.data(), w, h);
                if (!longer)
                    inputs.push_back(frame);
                pair.b = frame;
                if (i)
                {
                    engine.run(pair);
                    if (!native)
                        engine.result.y.save(out, w, h);
                    if (temporal)
                        engine.saveTrace(trace);
                }
                pair.a = frame;
            }
        }
        if (in.peek() != EOF)
            throw E_FAIL;
        if (longer)
            break;
        Query done = query(D3D11_QUERY_EVENT);
        auto run = [&](int i) {
            if (i % n == 0)
                engine.reset();
            size_t index = i + i / n;
            Pair pair{inputs[index], inputs[index + 1]};
            engine.run(pair);
            ctx->End(done.Get());
            waitFor<BOOL>(done);
        };
        for (int i = 0; i < 24; i++)
            run(i);
        for (int trial = 0; trial < 3; trial++)
        {
            Load load;
            auto start = Clock::now();
            std::vector<double> ms;
            int misses = 0;
            for (int j = 0; j < 60; j++)
            {
                auto deadline = start + std::chrono::microseconds(1001000LL * (j + 1) / 30);
                auto before = Clock::now();
                run(trial * 60 + j);
                auto after = Clock::now();
                ms.push_back(std::chrono::duration<double, std::milli>(after - before).count());
                if (after > deadline)
                    misses++;
                std::this_thread::sleep_until(deadline);
            }
            std::sort(ms.begin(), ms.end());
            fprintf(csv, "%u,%u,%d,%.5f,%.5f,%d,", w, h, trial + 1, (ms[29] + ms[30]) / 2, ms[56], misses);
            load.report(csv);
            fflush(csv);
        }
        printf("%s %s complete\n", prefix.c_str(), key.c_str());
    }
    fclose(csv);
}

// File adapter for consecutive progressive frames. No extrapolation past EOF.
void stream(UINT w, UINT h)
{
    if (!w || !h || (w | h) & 1 || w > 8192 || h > 8192)
        throw E_INVALIDARG;
    std::ifstream in("source.nv12", std::ios::binary);
    std::ofstream out("doubled.nv12", std::ios::binary);
    size_t bytes = size_t(w) * h * 3 / 2;
    Bytes buf(bytes);
    if (!in.read((char *)buf.data(), bytes))
        throw E_FAIL;
    Interpolator engine(w, h);
    Pair p;
    p.a.make(w, h);
    p.b.make(w, h);
    p.a.upload(buf.data(), w, h);
    out.write((char *)buf.data(), bytes);
    std::ofstream trace;
    if (temporal)
        trace.open(tracking ? "tracks.bin" : regional ? "regions.bin" : "cadence.bin", std::ios::binary);
    int n = 1;
    while (in.read((char *)buf.data(), bytes))
    {
        p.b.upload(buf.data(), w, h);
        engine.run(p);
        if (temporal)
            engine.saveTrace(trace);
        engine.result.y.save(out, w, h);
        engine.result.uv.save(out, w, h / 2);
        out.write((char *)buf.data(), bytes);
        std::swap(p.a, p.b);
        n++;
    }
    if (!in.eof() || in.gcount() || !out)
        throw E_FAIL;
    printf("%d -> %d frames at %ux%u\n", n, 2 * n - 1, w, h);
}
// Alternate both policies over each resident 30-pair clip, reversing order
// on the second pass. Only midpoint and synthesis consume tracked data.
void pairedTiming()
{
    if (!tracking || std::string(inputRate) != "30")
        throw E_INVALIDARG;
    Shader trackedMid = mid, trackedSynth = synth;
    tracking = false;
    Shader fixedMid = compile("midpoint"), fixedSynth = compile("synth");
    tracking = true;
    std::ofstream out("tracked-paired.csv");
    out << "width,height,clip,pass,order,method,gpu_ms_per_pair\n";
    auto disjoint = query(D3D11_QUERY_TIMESTAMP_DISJOINT);
    auto start = query(D3D11_QUERY_TIMESTAMP), end = query(D3D11_QUERY_TIMESTAMP);
    for (auto [w, h] : std::vector<std::pair<UINT, UINT>>{
             {720, 480}, {960, 540}, {1280, 720}, {1440, 1080}, {1920, 1080}, {2560, 1440}, {3840, 2160}})
    {
        std::ifstream in(std::to_string(w) + ".seq", std::ios::binary);
        Bytes bytes(size_t(w) * h * 3 / 2);
        Interpolator engine(w, h);
        std::vector<Frame> frames(31);
        for (auto &frame : frames)
            frame.make(w, h);
        for (int clip = 0; clip < 6; clip++)
        {
            for (size_t i = 0; i < frames.size(); ++i)
            {
                if (i)
                    in.seekg(bytes.size(), std::ios::cur);
                if (!in.read((char *)bytes.data(), bytes.size()))
                    throw E_FAIL;
                frames[i].upload(bytes.data(), w, h);
            }
            for (int pass = -1; pass < 2; pass++)
                for (int order = 0; order < 2; order++)
                {
                    tracking = (order == (pass == 1 ? 0 : 1));
                    mid = tracking ? trackedMid : fixedMid;
                    synth = tracking ? trackedSynth : fixedSynth;
                    engine.reset();
                    ctx->Begin(disjoint.Get());
                    ctx->End(start.Get());
                    for (int j = 0; j < 30; j++)
                    {
                        Pair p{frames[j], frames[j + 1]};
                        engine.run(p);
                    }
                    ctx->End(end.Get());
                    ctx->End(disjoint.Get());
                    auto info = waitFor<D3D11_QUERY_DATA_TIMESTAMP_DISJOINT>(disjoint);
                    if (info.Disjoint || !info.Frequency)
                        throw E_FAIL;
                    double ms =
                        1000.0 * (waitFor<UINT64>(end) - waitFor<UINT64>(start)) / info.Frequency / 30;
                    if (pass >= 0)
                        out << w << ',' << h << ',' << clip << ',' << pass << ',' << order << ','
                            << (tracking ? "tracked" : "regional") << ',' << ms << '\n';
                }
            tracking = true;
        }
        if (!out)
            throw E_FAIL;
        printf("paired %u complete\n", w);
    }
    mid = trackedMid;
    synth = trackedSynth;
}

int main(int argc, char **argv)
try
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    D3D_FEATURE_LEVEL fl;
    CHECK(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                            &device, &fl, &ctx));
    if (fl < D3D_FEATURE_LEVEL_11_0)
        throw E_FAIL;
    ComPtr<IDXGIDevice> dx;
    CHECK(device.As(&dx));
    ComPtr<IDXGIAdapter> ad;
    CHECK(dx->GetAdapter(&ad));
    DXGI_ADAPTER_DESC desc;
    CHECK(ad->GetDesc(&desc));
    printf("%ls\n", desc.Description);
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    ComPtr<ID3D11SamplerState> sampler;
    CHECK(device->CreateSamplerState(&sd, &sampler));
    ctx->CSSetSamplers(0, 1, sampler.GetAddressOf());
    if (argc >= 3 && (std::string(argv[1]) == "--temporal" || std::string(argv[1]) == "--regional" ||
                      std::string(argv[1]) == "--tracked"))
    {
#if !defined(ADAPTIVE) && !defined(ADAPTIVE_STRONG)
        throw E_INVALIDARG;
#endif
        tracking = std::string(argv[1]) == "--tracked";
        regional = tracking || std::string(argv[1]) == "--regional";
        temporal = true;
        inputRate = argv[2];
        if (std::string(inputRate) != "24" && std::string(inputRate) != "30" &&
            std::string(inputRate) != "60")
            throw E_INVALIDARG;
        argc -= 2;
        argv += 2;
        if (argc < 2)
            throw E_INVALIDARG;
    }
    if (regional)
        regions = compile("classifyRegion");
    if (tracking)
        follow = compile("follow");
    detect = compile("detect");
    down = compile("down");
    first = compile("search", true);
    searchCS = compile("search");
    mid = compile("midpoint");
    synth = compile("synth");
    if (argc == 2 && std::string(argv[1]) == "--paired")
    {
        pairedTiming();
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--sequence")
    {
        timeBeginPeriod(1);
        sequences();
        timeEndPeriod(1);
        return 0;
    }
    if (argc == 4 && std::string(argv[1]) == "--stream")
    {
        stream(atoi(argv[2]), atoi(argv[3]));
        return 0;
    }
    if (temporal)
        throw E_INVALIDARG;
    if (argc != 1 && (argc != 2 || std::string(argv[1]) != "--quality"))
        throw E_INVALIDARG;
    bool bench = argc < 2 || std::string(argv[1]) != "--quality";
    FILE *csv = bench ? fopen("timings.csv", "w") : nullptr;
    if (bench && !csv)
        throw E_FAIL;
    if (csv)
        fprintf(csv, "width,height,trial,timestamps,median_ms,p95_ms,paced_hz,misses,wall_ms,wall_p95,gpu3d,"
                     "decode,copy,other,ofa_process,ofa_device,ofa_samples\n");
    timeBeginPeriod(1);
    for (auto [w, h] : std::vector<std::pair<UINT, UINT>>{
             {720, 480}, {960, 540}, {1280, 720}, {1440, 1080}, {1920, 1080}, {2560, 1440}, {3840, 2160}})
        test(w, h, csv, bench);
    timeEndPeriod(1);
    if (csv)
        fclose(csv);
    return 0;
}
catch (HRESULT hr)
{
    fprintf(stderr, "failed %08lx\n", hr);
    return 1;
}
