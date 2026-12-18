// Plays a clip through LAV and the renderer and records every picture handed to Present().
// playback.exe renderer.ax LAV-x64-folder clip width height command...
//   on off            frame interpolation          vp=0|1 upscaling=N stats=0|1  other settings
//   run pause stop    graph state                  wait=MS             keep running
//   seek=PERCENT      of the duration              step                one frame
//   dib=FILE          displayedImage               snapshot=FILE       GetCurrentImage
//   delay=MS          extra time per Present()     trace=FILE          write and clear the records
//   info              statistics                   registry            check loading and saving
#define wmain play_wmain // shares the graph helpers of the CNN playback test
#include "../D3D11H264Reference/Playback/play.cpp"
#undef wmain
#include <d3d11.h>
#include <dxgi1_2.h>
#include <algorithm>
#include <mutex>
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")

struct Shown
{
    LONGLONG qpc;
    REFERENCE_TIME clock;
    UINT id;                       // this Present()
    UINT counted, refresh, synced; // latest one known to be on the screen
    double center = -1, variance = 0;
};

// A strip through the middle of each back buffer, read a few pictures later to avoid stalls.
struct Recorder
{
    static constexpr int ROWS = 4, RING = 8;
    std::mutex lock;
    std::vector<Shown> shown;
    CComPtr<ID3D11Texture2D> strips[RING];
    size_t owner[RING];
    int next = 0;
    CComPtr<IReferenceClock> clock;
    std::atomic<int> delay{0};

    void read(ID3D11DeviceContext *ctx, int i)
    {
        if (!strips[i] || owner[i] == SIZE_MAX)
            return;
        D3D11_TEXTURE2D_DESC d;
        strips[i]->GetDesc(&d);
        D3D11_MAPPED_SUBRESOURCE map{};
        if (SUCCEEDED(ctx->Map(strips[i], 0, D3D11_MAP_READ, 0, &map)))
        {
            double sum = 0, first = 0, second = 0;
            for (UINT y = 0; y < d.Height; y++)
                for (UINT x = 0; x < d.Width; x++)
                {
                    auto px = ((const UINT *)((const BYTE *)map.pData + y * map.RowPitch))[x];
                    double green = d.Format == DXGI_FORMAT_R10G10B10A2_UNORM ? (px >> 10 & 1023) / 1023. : (px >> 8 & 255) / 255.;
                    double v = std::max(0., green - 0.25); // the bar is much brighter than the background
                    sum += v;
                    first += v * (x + .5);
                    second += v * (x + .5) * (x + .5);
                }
            ctx->Unmap(strips[i], 0);
            if (sum > 0 && owner[i] < shown.size())
            {
                shown[owner[i]].center = first / sum / d.Width;
                shown[owner[i]].variance = (second / sum - first / sum * first / sum) / d.Width / d.Width;
            }
        }
        owner[i] = SIZE_MAX;
    }

    void add(IDXGISwapChain *chain)
    {
        std::lock_guard guard(lock);
        CComPtr<ID3D11Device> device;
        CComPtr<ID3D11Texture2D> back;
        if (FAILED(chain->GetDevice(IID_PPV_ARGS(&device))) || FAILED(chain->GetBuffer(0, IID_PPV_ARGS(&back))))
            return;
        CComPtr<ID3D11DeviceContext> ctx;
        device->GetImmediateContext(&ctx);
        Shown s{};
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        s.qpc = now.QuadPart;
        if (clock)
            clock->GetTime(&s.clock);
        D3D11_TEXTURE2D_DESC d;
        back->GetDesc(&d);
        read(ctx, next);
        const D3D11_BOX box{0, d.Height / 2, 0, d.Width, d.Height / 2 + ROWS, 1};
        CComPtr<ID3D11Texture2D> &strip = strips[next];
        D3D11_TEXTURE2D_DESC sd{};
        if (strip)
            strip->GetDesc(&sd);
        if (sd.Width != d.Width || sd.Format != d.Format)
        {
            strip.Release();
            sd = d;
            sd.Height = ROWS;
            sd.Usage = D3D11_USAGE_STAGING;
            sd.BindFlags = 0;
            sd.MiscFlags = 0;
            sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (FAILED(device->CreateTexture2D(&sd, nullptr, &strip)))
                return;
        }
        ctx->CopySubresourceRegion(strip, 0, 0, 0, 0, back, 0, &box);
        owner[next] = shown.size();
        next = (next + 1) % RING;
        shown.push_back(s);
    }

    void presented(IDXGISwapChain *chain)
    {
        std::lock_guard guard(lock);
        if (shown.empty())
            return;
        auto &s = shown.back();
        chain->GetLastPresentCount(&s.id);
        DXGI_FRAME_STATISTICS stats{};
        if (SUCCEEDED(chain->GetFrameStatistics(&stats)))
        {
            s.counted = stats.PresentCount;
            s.refresh = stats.PresentRefreshCount;
            s.synced = stats.SyncRefreshCount;
        }
    }

    void save(const std::wstring &path)
    {
        std::lock_guard guard(lock);
        LARGE_INTEGER frequency;
        QueryPerformanceFrequency(&frequency);
        std::ofstream out(path.c_str());
        out.precision(12);
        out << "ms,clock,id,counted,refresh,synced,center,variance\n";
        for (auto &s : shown)
            out << s.qpc * 1000. / frequency.QuadPart << ',' << s.clock / 10000. << ',' << s.id << ',' << s.counted << ','
                << s.refresh << ',' << s.synced << ',' << s.center << ',' << s.variance << '\n';
        printf("trace %zu pictures\n", shown.size());
        shown.clear();
        for (auto &o : owner)
            o = SIZE_MAX;
    }
} recorder;

using PresentFn = HRESULT(STDMETHODCALLTYPE *)(IDXGISwapChain *, UINT, UINT);
PresentFn realPresent = nullptr;
HRESULT STDMETHODCALLTYPE hookedPresent(IDXGISwapChain *chain, UINT interval, UINT flags)
{
    recorder.add(chain);
    if (int ms = recorder.delay)
        Sleep(ms);
    HRESULT hr = realPresent(chain, interval, flags);
    recorder.presented(chain);
    return hr;
}

// All swap chains of the process share one virtual function table.
void hookPresent(HWND wnd)
{
    CComPtr<ID3D11Device> device;
    CHECK(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr));
    CComPtr<IDXGIFactory2> factory;
    CHECK(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = desc.Height = 16;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    CComPtr<IDXGISwapChain1> chain;
    CHECK(factory->CreateSwapChainForHwnd(device, wnd, &desc, nullptr, nullptr, &chain));
    void **table = *reinterpret_cast<void ***>(chain.p);
    DWORD old;
    if (!VirtualProtect(table + 8, sizeof(void *), PAGE_EXECUTE_READWRITE, &old))
        throw HRESULT_FROM_WIN32(GetLastError());
    realPresent = reinterpret_cast<PresentFn>(InterlockedExchangePointer(table + 8, reinterpret_cast<void *>(&hookedPresent)));
    VirtualProtect(table + 8, sizeof(void *), old, &old);
}

void writeFile(const std::wstring &path, const void *data, size_t size)
{
    if (!std::ofstream(path.c_str(), std::ios::binary).write((const char *)data, size))
        throw E_FAIL;
}

int wmain(int argc, wchar_t **argv)
try
{
    if (argc < 7)
    {
        puts("playback renderer.ax LAV-x64-folder clip width height command...");
        return 1;
    }
    setvbuf(stdout, nullptr, _IONBF, 0);
    for (auto &o : recorder.owner)
        o = SIZE_MAX;
    CHECK(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));
    const int w = _wtoi(argv[4]), h = _wtoi(argv[5]);
    HWND dummy = CreateWindowW(L"STATIC", L"", WS_POPUP, 0, 0, 16, 16, nullptr, nullptr, GetModuleHandle(nullptr), nullptr);
    hookPresent(dummy);
    // Visible but never activated: a hidden window is not presented at the display rate.
    RECT area{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0);
    HWND wnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"STATIC", L"Playback test", WS_POPUP,
                               std::max<int>(area.left, area.right - w), std::max<int>(area.top, area.bottom - h), w, h, nullptr, nullptr,
                               GetModuleHandle(nullptr), nullptr);
    if (w < 1 || h < 1 || !wnd)
        throw E_FAIL;
    ShowWindow(wnd, SW_SHOWNOACTIVATE);

    CComPtr<IGraphBuilder> graph;
    CHECK(graph.CoCreateInstance(CLSID_FilterGraph));
    std::wstring lav = argv[2];
    auto src = create<IBaseFilter>((lav + L"\\LAVSplitter.ax").c_str(), L"{B98D13E7-55DB-4385-A33D-09FD1BA26338}");
    auto dec = create<IBaseFilter>((lav + L"\\LAVVideo.ax").c_str(), L"{EE30215D-164F-4A92-A4EB-9D4C13390F9F}");
    CComPtr<IBaseFilter> ren;
    Settings_t cfg;
    {
        TestBackend backend; // redirects HKCU, the user's settings stay untouched
        backend.select(true);
        const bool registry = !wcscmp(argv[6], L"registry");
        const wchar_t *path = L"Software\\MPC-BE Filters\\MPC Video Renderer";
        DWORD value = 1, size = sizeof(value);
        if (registry)
            CHECK(HRESULT_FROM_WIN32(RegSetKeyValueW(HKEY_CURRENT_USER, path, L"FrameInterpolation", REG_DWORD, &value, size)));
        ren = create<IBaseFilter>(argv[1], L"{71F080AA-8661-4093-B15E-4F6903E77D0A}");
        CComQIPtr<IVideoRenderer> vr(ren);
        vr->GetSettings(cfg);
        if (cfg.bFrameInterpolation != registry)
            throw E_FAIL;
        if (registry)
        {
            for (DWORD want : {0, 1})
            {
                cfg.bFrameInterpolation = want != 0;
                vr->SetSettings(cfg);
                CHECK(vr->SaveSettings());
                CHECK(HRESULT_FROM_WIN32(RegGetValueW(HKEY_CURRENT_USER, path, L"FrameInterpolation", RRF_RT_REG_DWORD, nullptr, &value, &size)));
                if (value != want)
                    throw E_FAIL;
            }
            puts("registry ok");
        }
    }
    CHECK(graph->AddFilter(src, L"LAV Source"));
    CHECK(graph->AddFilter(dec, L"LAV Video"));
    CHECK(graph->AddFilter(ren, L"MPC VR"));
    CComQIPtr<IFileSourceFilter> file(src);
    CComQIPtr<IVideoRenderer> vr(ren);
    CComQIPtr<IVideoWindow> window(ren);
    CComQIPtr<IBasicVideo> video(ren);
    CComQIPtr<IQualProp, &IID_IQualProp> qp(ren);
    CComQIPtr<IExFilterConfig> ex(ren);
    CComQIPtr<IMediaControl> ctl(graph);
    CComQIPtr<IMediaSeeking> seek(graph);
    CComQIPtr<IMediaFilter> filter(graph);
    CComQIPtr<IVideoFrameStep> stepper(graph);
    if (!file || !vr || !window || !video || !qp || !ex || !ctl || !seek || !filter || !stepper)
        throw E_NOINTERFACE;
    CHECK(file->Load(argv[3], nullptr));
    CHECK(window->put_Owner((OAHWND)wnd));
    cfg.bExclusiveFS = false;
    cfg.iHdrToggleDisplay = 0;
    cfg.bHdrPassthrough = false;
    cfg.bFrameInterpolation = false;
    vr->SetSettings(cfg);
    connect(graph, src, dec);
    connect(graph, dec, ren);
    CHECK(graph->SetDefaultSyncSource());
    CHECK(filter->GetSyncSource(&recorder.clock));
    CHECK(window->SetWindowPosition(0, 0, w, h));
    CHECK(video->SetDestinationPosition(0, 0, w, h));

    for (int i = 6; i < argc; i++)
    {
        std::wstring command = argv[i], text;
        if (auto p = command.find(L'='); p != command.npos)
        {
            text = command.substr(p + 1);
            command.resize(p);
        }
        const int number = _wtoi(text.c_str());
        if (command == L"registry")
            continue;
        else if (command == L"on" || command == L"off")
        {
            cfg.bFrameInterpolation = command == L"on";
            vr->SetSettings(cfg);
        }
        else if (command == L"vp")
        {
            cfg.bVPScaling = number != 0;
            vr->SetSettings(cfg);
        }
        else if (command == L"stats")
        {
            cfg.bShowStats = number != 0;
            vr->SetSettings(cfg);
        }
        else if (command == L"upscaling")
        {
            cfg.iUpscaling = number;
            vr->SetSettings(cfg);
        }
        else if (command == L"run")
            CHECK(ctl->Run());
        else if (command == L"pause")
        {
            CHECK(ctl->Pause());
            OAFilterState state;
            ctl->GetState(5000, &state);
            pump(200);
        }
        else if (command == L"stop")
            CHECK(ctl->Stop());
        else if (command == L"wait")
            pump(number);
        else if (command == L"seek")
        {
            REFERENCE_TIME duration = 0;
            CHECK(seek->GetDuration(&duration));
            duration = duration * number / 100;
            CHECK(seek->SetPositions(&duration, AM_SEEKING_AbsolutePositioning, nullptr, AM_SEEKING_NoPositioning));
            pump(400);
        }
        else if (command == L"step")
        {
            CHECK(stepper->Step(1, nullptr));
            CComQIPtr<IMediaEvent> events(graph);
            long code = 0;
            LONG_PTR a, b;
            for (auto end = GetTickCount64() + 3000; code != EC_STEP_COMPLETE && GetTickCount64() < end; pump(10))
                while (code != EC_STEP_COMPLETE && events->GetEvent(&code, &a, &b, 0) == S_OK)
                    events->FreeEventParams(code, a, b);
            if (code != EC_STEP_COMPLETE)
                throw E_FAIL;
            pump(100);
        }
        else if (command == L"dib")
        {
            void *dib = nullptr;
            unsigned size = 0;
            CHECK(ex->Flt_GetBin("displayedImage", &dib, &size));
            writeFile(text, dib, size);
            LocalFree(dib);
        }
        else if (command == L"snapshot")
        {
            long size = 0;
            CHECK(video->GetCurrentImage(&size, nullptr));
            Bytes dib(size);
            CHECK(video->GetCurrentImage(&size, (long *)dib.data()));
            writeFile(text, dib.data(), size);
        }
        else if (command == L"delay")
            recorder.delay = number;
        else if (command == L"trace")
            recorder.save(text);
        else if (command == L"info")
        {
            std::wstring s;
            int drawn = 0, dropped = 0;
            CHECK(vr->GetVideoProcessorInfo(s));
            CHECK(qp->get_FramesDrawn(&drawn));
            CHECK(qp->get_FramesDroppedInRenderer(&dropped));
            printf("%ls\ndrawn %d dropped %d\n", s.c_str(), drawn, dropped);
        }
        else
        {
            printf("unknown command %ls\n", argv[i]);
            throw E_INVALIDARG;
        }
    }
    CHECK(ctl->Stop());
    puts("PASS");
    return 0;
}
catch (HRESULT hr)
{
    printf("ERROR %08lX\n", hr);
    return 2;
}
