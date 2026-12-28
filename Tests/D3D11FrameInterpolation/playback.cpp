// Plays a clip through LAV and the renderer and records every picture handed to Present().
// playback.exe renderer.ax LAV-x64-folder clip width height command...
//   prerotate         first command: rotate 180 before connecting    rotate=N   rotate after connecting
//   on off            frame interpolation          vp=0|1 upscaling=N stats=0|1 format=0|8|10|16  other settings
//   run pause stop    graph state                  wait=MS             keep running
//   seek=PERCENT      of the duration              step                one frame
//   dib=FILE          displayedImage               snapshot=FILE       GetCurrentImage
//   hdr=0|1 rtx=0|1   passthrough, RTX Video HDR   superres=N          Super Resolution
//   delay=MS          extra time per Present()     upstream=MS         extra time before every sample
//   readback=MS       time until the film detection can read its result, as on a slow GPU
//   brightness=N      ProcAmp brightness            hardware=0|1        toggle hardware video processing
//   trace=FILE        write and clear the records  page=FILE           switch on in the settings page
//   info              statistics                   registry            check loading and saving
//   subtitleTiming    report frame duration and display rate for subtitle providers
//   native            first command: let LAV decode on the GPU and hand over its textures
#define wmain play_wmain // shares the graph helpers of the CNN playback test
#include "../D3D11H264Reference/Playback/play.cpp"
#undef wmain
#include <d3d11.h>
#include <mfapi.h>
#include <evr.h>
#include <evr9.h>
#pragma comment(lib, "mfuuid.lib")
#include <dxgi1_2.h>
#include "resource.h"
#include <SubRenderIntf.h>
#include "ID3DVideoMemoryConfiguration.h"
#include <algorithm>
#include <memory>
#include <mutex>
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "gdi32.lib")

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

    // Reads the latest pictures, too. Only while the renderer does not draw.
    void finish()
    {
        std::lock_guard guard(lock);
        for (int i = 0; i < RING; i++)
            if (strips[i])
            {
                CComPtr<ID3D11Device> device;
                CComPtr<ID3D11DeviceContext> ctx;
                strips[i]->GetDevice(&device);
                device->GetImmediateContext(&ctx);
                read(ctx, i);
            }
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

    // start: clock time of the begin of the stream, if it is running
    void save(const std::wstring &path, REFERENCE_TIME start)
    {
        std::lock_guard guard(lock);
        LARGE_INTEGER frequency;
        QueryPerformanceFrequency(&frequency);
        std::ofstream out(path.c_str());
        out.precision(12);
        out << "ms,clock,stream,id,counted,refresh,synced,center,variance\n";
        for (auto &s : shown)
            out << s.qpc * 1000. / frequency.QuadPart << ',' << s.clock / 10000. << ',' << (s.clock - start) / 10000. << ',' << s.id << ',' << s.counted << ','
                << s.refresh << ',' << s.synced << ',' << s.center << ',' << s.variance << '\n';
        printf("trace %zu pictures\n", shown.size());
        shown.clear();
        for (auto &o : owner)
            o = SIZE_MAX;
    }
} recorder;

void *patch(IUnknown *object, int index, void *replacement)
{
    void **table = *reinterpret_cast<void ***>(object);
    DWORD old;
    if (!VirtualProtect(table + index, sizeof(void *), PAGE_EXECUTE_READWRITE, &old))
        throw HRESULT_FROM_WIN32(GetLastError());
    void *original = InterlockedExchangePointer(table + index, replacement);
    VirtualProtect(table + index, sizeof(void *), old, &old);
    return original;
}

void waitUntil(LONGLONG start, int ms)
{
    LARGE_INTEGER now, frequency;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&now);
    const LONGLONG end = start + frequency.QuadPart * ms / 1000;
    Sleep((DWORD)std::max(0LL, (end - now.QuadPart) * 1000 / frequency.QuadPart - 3)); // Sleep() alone is up to 1 ms too long
    do
        QueryPerformanceCounter(&now);
    while (now.QuadPart < end);
}

// The film detection reads its result from a small buffer. If it is not there at the first attempt, this takes longer.
using MapFn = HRESULT(STDMETHODCALLTYPE *)(ID3D11DeviceContext *, ID3D11Resource *, UINT, D3D11_MAP, UINT, D3D11_MAPPED_SUBRESOURCE *);
MapFn realMap = nullptr;
std::atomic<int> readback{0}, waits{0};
HRESULT STDMETHODCALLTYPE hookedMap(ID3D11DeviceContext *ctx, ID3D11Resource *resource, UINT index, D3D11_MAP type, UINT flags, D3D11_MAPPED_SUBRESOURCE *map)
{
    const int ms = readback;
    CComQIPtr<ID3D11Buffer> buffer(resource);
    D3D11_BUFFER_DESC d{};
    if (buffer)
        buffer->GetDesc(&d);
    if (ms && type == D3D11_MAP_READ && d.ByteWidth == 16)
    {
        static ID3D11Resource *waiting = nullptr; // for this result since the first attempt
        static LONGLONG first = 0;
        LARGE_INTEGER now, frequency;
        QueryPerformanceCounter(&now);
        QueryPerformanceFrequency(&frequency);
        if (waiting != resource)
        {
            HRESULT hr = realMap(ctx, resource, index, type, flags | D3D11_MAP_FLAG_DO_NOT_WAIT, map);
            if (hr != DXGI_ERROR_WAS_STILL_DRAWING)
                return hr;
            ctx->Flush();
            waiting = resource;
            first = now.QuadPart;
            waits++;
        }
        if (flags & D3D11_MAP_FLAG_DO_NOT_WAIT && now.QuadPart < first + frequency.QuadPart * ms / 1000)
            return DXGI_ERROR_WAS_STILL_DRAWING;
        waitUntil(first, ms);
        waiting = nullptr;
        flags &= ~D3D11_MAP_FLAG_DO_NOT_WAIT;
    }
    return realMap(ctx, resource, index, type, flags, map);
}

// Each device context has its own table of functions, so this needs the one of the renderer.
void hookMap(IDXGISwapChain *chain)
{
    CComPtr<ID3D11Device> device;
    CComPtr<ID3D11DeviceContext> ctx;
    if (FAILED(chain->GetDevice(IID_PPV_ARGS(&device))))
        return;
    device->GetImmediateContext(&ctx);
    void *current = (*reinterpret_cast<void ***>(ctx.p))[14];
    if (current == reinterpret_cast<void *>(&hookedMap))
        return;
    realMap = reinterpret_cast<MapFn>(current);
    patch(ctx, 14, reinterpret_cast<void *>(&hookedMap));
}

using PresentFn = HRESULT(STDMETHODCALLTYPE *)(IDXGISwapChain *, UINT, UINT);
PresentFn realPresent = nullptr;
std::atomic<int> buffers{0}; // of the swap chain

HRESULT STDMETHODCALLTYPE hookedPresent(IDXGISwapChain *chain, UINT interval, UINT flags)
{
    recorder.add(chain);
    DXGI_SWAP_CHAIN_DESC desc;
    if (SUCCEEDED(chain->GetDesc(&desc)))
        buffers = desc.BufferCount;
    if (readback)
        hookMap(chain);
    if (int ms = recorder.delay)
        Sleep(ms);
    HRESULT hr = realPresent(chain, interval, flags);
    recorder.presented(chain);
    return hr;
}

// A decoder that is slower than usual.
using ReceiveFn = HRESULT(STDMETHODCALLTYPE *)(IMemInputPin *, IMediaSample *);
ReceiveFn realReceive = nullptr;
std::atomic<int> upstream{0}, samples{0}, textures{0};
HRESULT STDMETHODCALLTYPE hookedReceive(IMemInputPin *pin, IMediaSample *sample)
{
    if (int ms = upstream)
    {
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        waitUntil(now.QuadPart, ms);
    }
    samples++;
    if (CComQIPtr<IMediaSampleD3D11>(sample))
        textures++;
    return realReceive(pin, sample);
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
    realPresent = reinterpret_cast<PresentFn>(patch(chain, 8, reinterpret_cast<void *>(&hookedPresent)));
}

void hookReceive(IBaseFilter *renderer)
{
    CComPtr<IEnumPins> pins;
    CComPtr<IPin> pin;
    CHECK(renderer->EnumPins(&pins));
    CHECK(pins->Next(1, &pin, nullptr));
    CComQIPtr<IMemInputPin> input(pin);
    if (!input)
        throw E_NOINTERFACE;
    realReceive = reinterpret_cast<ReceiveFn>(patch(input, 6, reinterpret_cast<void *>(&hookedReceive)));
}

void writeFile(const std::wstring &path, const void *data, size_t size)
{
    if (!std::ofstream(path.c_str(), std::ios::binary).write((const char *)data, size))
        throw E_FAIL;
}

struct PageSite : IPropertyPageSite
{
    STDMETHODIMP QueryInterface(REFIID iid, void **object) override
    {
        *object = iid == IID_IUnknown || iid == __uuidof(IPropertyPageSite) ? this : nullptr;
        return *object ? S_OK : E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return 2; }
    STDMETHODIMP_(ULONG) Release() override { return 1; }
    STDMETHODIMP OnStatusChange(DWORD) override { return S_OK; }
    STDMETHODIMP GetLocaleID(LCID *id) override { return *id = GetUserDefaultLCID(), S_OK; }
    STDMETHODIMP GetPageContainer(IUnknown **) override { return E_NOTIMPL; }
    STDMETHODIMP TranslateAccelerator(MSG *) override { return S_FALSE; }
};

#define EXPECT(condition)                                                                                                        \
    do                                                                                                                           \
    {                                                                                                                            \
        if (!(condition))                                                                                                        \
        {                                                                                                                        \
            printf("line %d: %s\n", __LINE__, #condition);                                                                       \
            throw E_FAIL;                                                                                                        \
        }                                                                                                                        \
    } while (0)

// Uses the settings page like the user does and leaves the interpolation switched on.
void settingsPage(const wchar_t *module, IBaseFilter *renderer, IVideoRenderer *vr, const std::wstring &image)
{
    TestBackend backend; // Apply writes to the registry
    backend.select(true);
    const auto context = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_SYSTEM_AWARE);
    auto page = create<IPropertyPage>(module, L"{DA46D181-07D6-441D-B314-019AEB10148A}");
    PageSite site;
    IUnknown *object = renderer;
    CHECK(page->SetPageSite(&site));
    CHECK(page->SetObjects(1, &object));
    PROPPAGEINFO info{sizeof(info)};
    CHECK(page->GetPageInfo(&info));
    CoTaskMemFree(info.pszTitle);
    CoTaskMemFree(info.pszDocString);
    CoTaskMemFree(info.pszHelpFile);
    const int w = info.size.cx, h = info.size.cy;
    HWND host = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"STATIC", L"", WS_POPUP, 0, 0, w, h, nullptr, nullptr,
                                GetModuleHandle(nullptr), nullptr);
    ShowWindow(host, SW_SHOWNOACTIVATE);
    const RECT rect{0, 0, w, h};
    CHECK(page->Activate(host, &rect, FALSE));
    CHECK(page->Show(SW_SHOW));
    HWND dialog = GetWindow(host, GW_CHILD);
    auto click = [&](int id) {
        HWND button = GetDlgItem(dialog, id);
        EXPECT(IsWindowEnabled(button));
        if (id != IDC_BUTTON1)
            CheckDlgButton(dialog, id, !IsDlgButtonChecked(dialog, id));
        SendMessageW(dialog, WM_COMMAND, MAKEWPARAM(id, BN_CLICKED), (LPARAM)button);
    };
    auto enabled = [&](int id) { return IsWindowEnabled(GetDlgItem(dialog, id)) != FALSE; };
    auto current = [&] {
        Settings_t sets;
        vr->GetSettings(sets);
        return sets.bFrameInterpolation;
    };
    auto stored = [&] {
        DWORD value = 2, size = sizeof(value);
        RegGetValueW(HKEY_CURRENT_USER, L"Software\\MPC-BE Filters\\MPC Video Renderer", L"FrameInterpolation", RRF_RT_REG_DWORD,
                     nullptr, &value, &size);
        return value;
    };
    EXPECT(!current() && !IsDlgButtonChecked(dialog, IDC_CHECK21) && page->IsPageDirty() == S_FALSE && enabled(IDC_CHECK5));
    click(IDC_CHECK21);
    EXPECT(page->IsPageDirty() == S_OK && !current() && enabled(IDC_CHECK5)); // VP scaling is for videos without interpolation
    click(IDC_CHECK1); // Direct3D 9
    EXPECT(!enabled(IDC_CHECK21));
    click(IDC_CHECK1);
    EXPECT(enabled(IDC_CHECK21));
    CHECK(page->Apply());
    EXPECT(current() && stored() == 1);
    pump(200);

    BITMAPINFOHEADER header{sizeof(header), w, -h, 1, 32};
    void *pixels = nullptr;
    HDC screen = GetDC(nullptr), dc = CreateCompatibleDC(screen);
    HBITMAP bitmap = CreateDIBSection(dc, (BITMAPINFO *)&header, DIB_RGB_COLORS, &pixels, nullptr, 0);
    auto previous = SelectObject(dc, bitmap);
    EXPECT(PrintWindow(host, dc, PW_CLIENTONLY));
    GdiFlush();
    Bytes dib(sizeof(header) + size_t(w) * h * 4);
    memcpy(dib.data(), &header, sizeof(header));
    memcpy(dib.data() + sizeof(header), pixels, size_t(w) * h * 4);
    writeFile(image, dib.data(), dib.size());
    SelectObject(dc, previous);
    DeleteObject(bitmap);
    DeleteDC(dc);
    ReleaseDC(nullptr, screen);

    click(IDC_BUTTON1); // Default, not applied
    EXPECT(!IsDlgButtonChecked(dialog, IDC_CHECK21) && enabled(IDC_CHECK5) && current() && stored() == 1);
    CHECK(page->Deactivate());
    CHECK(page->SetObjects(0, nullptr));
    CHECK(page->SetPageSite(nullptr));
    DestroyWindow(host);
    SetThreadDpiAwarenessContext(context);
    EXPECT(current());
    printf("settings page ok, %dx%d\n", w, h);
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
    const bool native = !wcscmp(argv[6], L"native");
    CComPtr<IBaseFilter> dec;
    {
        std::unique_ptr<TestBackend> settings; // the user's settings of LAV stay untouched
        if (native)
        {
            settings = std::make_unique<TestBackend>();
            settings->select(true);
            const DWORD d3d11 = 5, device = UINT_MAX; // a certain device would copy the pictures to the memory
            const wchar_t *path = L"Software\\LAV\\Video\\HWAccel";
            HKEY key = nullptr;
            CHECK(HRESULT_FROM_WIN32(RegCreateKeyExW(HKEY_CURRENT_USER, path, 0, nullptr, REG_OPTION_VOLATILE, KEY_SET_VALUE, nullptr, &key, nullptr)));
            RegCloseKey(key);
            CHECK(HRESULT_FROM_WIN32(RegSetKeyValueW(HKEY_CURRENT_USER, path, L"HWAccel", REG_DWORD, &d3d11, sizeof(d3d11))));
            CHECK(HRESULT_FROM_WIN32(RegSetKeyValueW(HKEY_CURRENT_USER, path, L"HWAccelDeviceD3D11", REG_DWORD, &device, sizeof(device))));
        }
        dec = create<IBaseFilter>((lav + L"\\LAVVideo.ax").c_str(), L"{EE30215D-164F-4A92-A4EB-9D4C13390F9F}");
    }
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
    if (!wcscmp(argv[6], L"prerotate"))
        CHECK(ex->Flt_SetInt("rotation", 180));
    connect(graph, src, dec);
    connect(graph, dec, ren);
    hookReceive(ren);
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
        if (command == L"registry" || command == L"native")
            continue;
        else if (command == L"on" || command == L"off")
        {
            cfg.bFrameInterpolation = command == L"on";
            vr->SetSettings(cfg);
        }
        else if (command == L"prerotate")
            continue;
        else if (command == L"rotate")
            CHECK(ex->Flt_SetInt("rotation", number));
        else if (command == L"vp")
        {
            cfg.bVPScaling = number != 0;
            vr->SetSettings(cfg);
        }
        else if (command == L"brightness")
        {
            CComQIPtr<IMFGetService> service(ren);
            CComPtr<IMFVideoProcessor> processor;
            if (!service) throw E_NOINTERFACE;
            CHECK(service->GetService(MR_VIDEO_MIXER_SERVICE, IID_PPV_ARGS(&processor)));
            DXVA2_ProcAmpValues values = {};
            values.Brightness.Value = static_cast<SHORT>(number);
            CHECK(processor->SetProcAmpValues(DXVA2_ProcAmp_Brightness, &values));
        }
        else if (command == L"hardware")
        {
            bool enabled = number != 0;
            cfg.VPFmts = {enabled, enabled, enabled, enabled};
            vr->SetSettings(cfg);
        }
        else if (command == L"stats")
        {
            cfg.bShowStats = number != 0;
            vr->SetSettings(cfg);
        }
        else if (command == L"hdr")
        {
            cfg.bHdrPassthrough = number != 0;
            vr->SetSettings(cfg);
        }
        else if (command == L"rtx")
        {
            cfg.bVPRTXVideoHDR = number != 0;
            vr->SetSettings(cfg);
        }
        else if (command == L"superres")
        {
            cfg.iVPSuperRes = number;
            vr->SetSettings(cfg);
        }
        else if (command == L"upscaling")
        {
            cfg.iUpscaling = number;
            vr->SetSettings(cfg);
        }
        else if (command == L"format")
        {
            cfg.iTexFormat = number;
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
        else if (command == L"upstream")
            upstream = number;
        else if (command == L"readback")
            readback = number;
        else if (command == L"page")
        {
            settingsPage(argv[1], ren, vr, text);
            vr->GetSettings(cfg);
        }
        else if (command == L"trace")
        {
            OAFilterState state;
            if (ctl->GetState(0, &state) == S_OK && state == State_Paused)
                recorder.finish();
            REFERENCE_TIME position = 0, now = 0;
            CHECK(seek->GetCurrentPosition(&position));
            CHECK(recorder.clock->GetTime(&now));
            recorder.save(text, now - position);
        }
        else if (command == L"subtitleTiming")
        {
            CComQIPtr<ISubRenderOptions> options(ren);
            if (!options) throw E_NOINTERFACE;
            ULONGLONG duration = 0;
            double hz = 0;
            bool doubled = false;
            CHECK(options->GetDouble("refreshRate", &hz));
            CHECK(options->GetUlonglong("frameRate", &duration));
            CHECK(ex->Flt_GetBool("doubleRate", &doubled));
            printf("Subtitle timing %d %llu %f\n", doubled, duration, hz);
        }
        else if (command == L"info")
        {
            std::wstring s;
            int drawn = 0, dropped = 0;
            CHECK(vr->GetVideoProcessorInfo(s));
            CHECK(qp->get_FramesDrawn(&drawn));
            CHECK(qp->get_FramesDroppedInRenderer(&dropped));
            printf("%ls\ndrawn %d dropped %d\ndecoder textures %d of %d\nwaited %d times\nbuffers %d\n", s.c_str(), drawn, dropped, textures.load(), samples.load(),
                   waits.load(), buffers.load());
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
