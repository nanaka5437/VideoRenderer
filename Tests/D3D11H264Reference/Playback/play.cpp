// Registration-free video-only TS test. Build with MSVC x64 /MT /std:c++20 /EHsc.
#define NOMINMAX
#include <windows.h>
#include <versionhelpers.h>
#include <dshow.h>
#include <dvdmedia.h>
#include <d3d9.h>
#include <atlbase.h>
#include <string>
#include <vector>
#include <cstdio>
#include <chrono>
#include <fstream>
#include "IVideoRenderer.h"
#include "FilterInterfaces.h"
#pragma comment(lib, "strmiids.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "user32.lib")
using Bytes = std::vector<BYTE>;
#define CHECK(call)                                                                                          \
    do                                                                                                       \
    {                                                                                                        \
        HRESULT h_ = (call);                                                                                 \
        if (FAILED(h_))                                                                                      \
        {                                                                                                    \
            printf("%s failed %08lX\n", #call, h_);                                                          \
            throw h_;                                                                                        \
        }                                                                                                    \
    } while (0)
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

template <class T> CComPtr<T> create(const wchar_t *file, const wchar_t *id)
{
    auto dll = LoadLibraryExW(file, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!dll)
        throw HRESULT_FROM_WIN32(GetLastError());
    using Factory = HRESULT(WINAPI *)(REFCLSID, REFIID, void **);
    auto factory = (Factory)GetProcAddress(dll, "DllGetClassObject");
    if (!factory)
        throw E_FAIL;
    CComPtr<IClassFactory> cf;
    CLSID cls{};
    CHECK(CLSIDFromString(id, &cls));
    CHECK(factory(cls, IID_PPV_ARGS(&cf)));
    CComPtr<T> obj;
    CHECK(cf->CreateInstance(nullptr, IID_PPV_ARGS(&obj)));
    return obj;
}

void connect(IGraphBuilder *graph, IBaseFilter *from, IBaseFilter *to)
{
    CComPtr<IEnumPins> oe;
    CHECK(from->EnumPins(&oe));
    CComPtr<IPin> out;
    while (oe->Next(1, &out, nullptr) == S_OK)
    {
        PIN_DIRECTION dir;
        out->QueryDirection(&dir);
        if (dir == PINDIR_OUTPUT)
        {
            CComPtr<IEnumPins> ie;
            CHECK(to->EnumPins(&ie));
            CComPtr<IPin> in;
            while (ie->Next(1, &in, nullptr) == S_OK)
            {
                in->QueryDirection(&dir);
                if (dir == PINDIR_INPUT)
                {
                    HRESULT hr = graph->ConnectDirect(out, in, nullptr);
                    printf("connect %08lX\n", hr);
                    if (SUCCEEDED(hr))
                        return;
                }
                in.Release();
            }
        }
        out.Release();
    }
    throw VFW_E_CANNOT_CONNECT;
}
void pump(int ms)
{
    auto end = GetTickCount64() + ms;
    while (GetTickCount64() < end)
    {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
        {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 4, QS_ALLINPUT);
    }
}

// Forward settings from the real page without writing HKCU.
struct Preview : IVideoRenderer, IPropertyPageSite
{
    IVideoRenderer *vr;
    Preview(IVideoRenderer *v) : vr(v)
    {
    }
    STDMETHOD(QueryInterface)(REFIID i, void **p) override
    {
        if (i == IID_IUnknown || i == __uuidof(IVideoRenderer))
            *p = static_cast<IVideoRenderer *>(this);
        else if (i == IID_IPropertyPageSite)
            *p = static_cast<IPropertyPageSite *>(this);
        else
        {
            *p = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    STDMETHOD_(ULONG, AddRef)() override
    {
        return 2;
    }
    STDMETHOD_(ULONG, Release)() override
    {
        return 1;
    }
    STDMETHOD(GetVideoProcessorInfo)(std::wstring &s) override
    {
        return vr->GetVideoProcessorInfo(s);
    }
    STDMETHOD_(bool, GetActive)() override
    {
        return vr->GetActive();
    }
    STDMETHOD_(void, GetSettings)(Settings_t &s) override
    {
        vr->GetSettings(s);
    }
    STDMETHOD_(void, SetSettings)(const Settings_t &s) override
    {
        vr->SetSettings(s);
    }
    STDMETHOD(SaveSettings)() override
    {
        return S_OK;
    }
    STDMETHOD(OnStatusChange)(DWORD) override
    {
        return S_OK;
    }
    STDMETHOD(GetLocaleID)(LCID *p) override
    {
        *p = LOCALE_USER_DEFAULT;
        return S_OK;
    }
    STDMETHOD(GetPageContainer)(IUnknown **) override
    {
        return E_NOTIMPL;
    }
    STDMETHOD(TranslateAccelerator)(MSG *) override
    {
        return S_FALSE;
    }
};
HWND combo = nullptr;
BOOL CALLBACK locate(HWND h, LPARAM)
{
    if (GetDlgCtrlID(h) == 1042)
        combo = h;
    return TRUE;
}

// The renderer selects its backend in the constructor. Redirect only this
// process while constructing it, without changing the user's MPC VR settings.
#pragma comment(lib, "advapi32.lib")
struct TestBackend
{
    HKEY root = nullptr;
    std::wstring path;
    bool redirected = false;
    void select(bool d3d11)
    {
        path = L"Software\\MpcVR-Regression-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
               std::to_wstring(GetTickCount64());
        DWORD created = 0;
        CHECK(HRESULT_FROM_WIN32(RegCreateKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, nullptr,
                                                 REG_OPTION_VOLATILE, KEY_ALL_ACCESS, nullptr, &root,
                                                 &created)));
        if (created != REG_CREATED_NEW_KEY)
        {
            RegCloseKey(root);
            root = nullptr;
            throw E_FAIL;
        }
        HKEY key = nullptr;
        for (auto sub :
             {L"Software", L"Software\\MPC-BE Filters", L"Software\\MPC-BE Filters\\MPC Video Renderer"})
        {
            CHECK(HRESULT_FROM_WIN32(RegCreateKeyExW(root, sub, 0, nullptr, REG_OPTION_VOLATILE,
                                                     KEY_SET_VALUE, nullptr, &key, nullptr)));
            RegCloseKey(key);
        }
        DWORD enabled = d3d11;
        CHECK(HRESULT_FROM_WIN32(RegSetKeyValueW(root, L"Software\\MPC-BE Filters\\MPC Video Renderer",
                                                 L"UseD3D11", REG_DWORD, &enabled, sizeof(enabled))));
        CHECK(HRESULT_FROM_WIN32(RegOverridePredefKey(HKEY_CURRENT_USER, root)));
        redirected = true;
    }
    ~TestBackend()
    {
        if (redirected)
            RegOverridePredefKey(HKEY_CURRENT_USER, nullptr);
        if (root)
        {
            RegDeleteTreeW(root, nullptr);
            RegCloseKey(root);
            RegDeleteKeyW(HKEY_CURRENT_USER, path.c_str());
        }
    }
};

int wmain(int argc, wchar_t **argv)
try
{
    const bool regression = argc == 9;
    const std::wstring suite = regression ? argv[8] : L"";
    if ((!regression && argc != 8) ||
        (regression && (wcscmp(argv[6], L"0") || (suite != L"legacy" && suite != L"vp" &&
                                                  suite != L"bypass" && suite != L"dx9" && suite != L"cnn"))))
    {
        puts(
            "play renderer.ax LAV-x64-folder file.ts width height seconds prefix [legacy|vp|bypass|dx9|cnn]");
        return 1;
    }
    setvbuf(stdout, nullptr, _IONBF, 0);
    CHECK(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));
    int w = _wtoi(argv[4]), h = _wtoi(argv[5]), seconds = _wtoi(argv[6]);
    HWND wnd = CreateWindowW(L"STATIC", L"Video test", WS_POPUP, 0, 0, w, h, nullptr, nullptr,
                             GetModuleHandle(nullptr), nullptr);
    if (w < 1 || h < 1 || !wnd)
        throw E_FAIL;
    CComPtr<IGraphBuilder> graph;
    CHECK(graph.CoCreateInstance(CLSID_FilterGraph));
    std::wstring lav = argv[2];
    auto src =
        create<IBaseFilter>((lav + L"\\LAVSplitter.ax").c_str(), L"{B98D13E7-55DB-4385-A33D-09FD1BA26338}");
    auto dec =
        create<IBaseFilter>((lav + L"\\LAVVideo.ax").c_str(), L"{EE30215D-164F-4A92-A4EB-9D4C13390F9F}");
    CComPtr<IBaseFilter> ren;
    {
        TestBackend backend;
        if (regression)
            backend.select(suite != L"dx9");
        ren = create<IBaseFilter>(argv[1], L"{71F080AA-8661-4093-B15E-4F6903E77D0A}");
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
    if (!file || !vr || !window || !video || !qp || !ex || !ctl || !seek)
        throw E_NOINTERFACE;
    CHECK(file->Load(argv[3], nullptr));
    CHECK(window->put_Owner((OAHWND)wnd));
    Settings_t cfg;
    cfg.bVPScaling = seconds < 0 || suite == L"vp";
    if (regression)
    {
        cfg.bUseD3D11 = suite != L"dx9";
        cfg.bHdrPassthrough = false;
        cfg.bUseDither = false;
    }
    cfg.bExclusiveFS = false;
    cfg.iHdrToggleDisplay = 0;
    vr->SetSettings(cfg);
    connect(graph, src, dec);
    connect(graph, dec, ren);
    CHECK(window->SetWindowPosition(0, 0, w, h));
    CHECK(video->SetDestinationPosition(0, 0, w, h));
    long iw = 0, ih = 0;
    __int64 sz = 0;
    CHECK(ex->Flt_GetInt64("originalVideoSize", &sz));
    printf("source %dx%d\n", int(sz), int(sz >> 32));
    video->GetVideoSize(&iw, &ih);
    printf("size %ldx%ld to %dx%d\n", iw, ih, w, h);
    Preview proxy(vr);
    auto page = create<IPropertyPage>(argv[1], L"{DA46D181-07D6-441D-B314-019AEB10148A}");
    CHECK(page->SetPageSite(&proxy));
    IUnknown *obj = static_cast<IVideoRenderer *>(&proxy);
    CHECK(page->SetObjects(1, &obj));
    RECT rc{0, 0, 900, 700};
    CHECK(page->Activate(wnd, &rc, FALSE));
    EnumChildWindows(wnd, locate, 0);
    const int available = combo ? int(SendMessage(combo, CB_GETCOUNT, 0, 0)) : 0;
    // Older builds without Anime4K or any CNN are the baseline.
    const bool current = available == UPSCALE_COUNT;
    if (!current && !(regression && (available == 6 || available == 9) && suite != L"cnn" && suite != L"bypass"))
        throw E_FAIL;
    auto select = [&](int mode) {
        wchar_t name[128]{};
        if (SendMessage(combo, CB_GETLBTEXTLEN, mode, 0) >= 128)
            throw E_FAIL;
        if (SendMessage(combo, CB_SETCURSEL, mode, 0) != mode)
            throw E_FAIL;
        SendMessage(combo, CB_GETLBTEXT, mode, (LPARAM)name);
        SendMessage(GetParent(combo), WM_COMMAND, MAKEWPARAM(1042, CBN_SELCHANGE), (LPARAM)combo);
        CHECK(page->Apply());
        vr->GetSettings(cfg);
        printf("UI %ls mode %d vpScaling=%d\n", name, cfg.iUpscaling, cfg.bVPScaling);
        if (cfg.iUpscaling != mode)
            throw E_FAIL;
    };
    auto info = [&]() {
        std::wstring s;
        CHECK(vr->GetVideoProcessorInfo(s));
        unsigned count = 0, drop = 0;
        auto pos = s.find(L"CNN passes: ");
        if (pos == s.npos || s.find(L"Second field drops: ") == s.npos)
            throw E_FAIL;
        swscanf_s(s.c_str() + pos, L"CNN passes: %u", &count);
        swscanf_s(s.c_str() + s.find(L"Second field drops: "), L"Second field drops: %u", &drop);
        printf("%ls\n", s.substr(pos, s.find(L"Graphics adapter") - pos).c_str());
        return std::pair(count, drop);
    };
    CHECK(ctl->Pause());
    pump(350);
    REFERENCE_TIME duration = 0;
    CHECK(seek->GetDuration(&duration));
    REFERENCE_TIME target = duration * 42 / 100;
    printf("target %.2f\n", target / 10000000.);
    CHECK(seek->SetPositions(&target, AM_SEEKING_AbsolutePositioning, nullptr, AM_SEEKING_NoPositioning));
    pump(650);
    // Force a paused repaint for the baseline too (same deinterlacing field).
    if (regression)
    {
        std::wstring details;
        CHECK(vr->GetVideoProcessorInfo(details));
        printf("%ls\n", details.c_str());
        if (details.find(suite == L"dx9" ? L"DirectX 9" : L"DirectX 11") != 0)
            throw E_FAIL;
        CComPtr<IEnumPins> pins;
        CHECK(ren->EnumPins(&pins));
        CComPtr<IPin> pin;
        while (pins->Next(1, &pin, nullptr) == S_OK)
        {
            AM_MEDIA_TYPE mt{};
            if (SUCCEEDED(pin->ConnectionMediaType(&mt)))
            {
                printf("renderer input %08lx", mt.subtype.Data1);
                if (mt.formattype == FORMAT_VideoInfo2 && mt.cbFormat >= sizeof(VIDEOINFOHEADER2))
                    printf(" flags=%08lx", reinterpret_cast<VIDEOINFOHEADER2 *>(mt.pbFormat)->dwControlFlags);
                puts("");
                CoTaskMemFree(mt.pbFormat);
                if (mt.pUnk)
                    mt.pUnk->Release();
            }
            pin.Release();
        }
    }
    std::vector<int> modes = {2, 6, 7, 8, 9, 10, 11};
    if (suite == L"legacy" || suite == L"dx9")
    {
        modes = {0, 1, 2, 3, 4, 5};
        if (suite == L"dx9" && current)
            modes.insert(modes.end(), {6, 7, 8, 9, 10, 11});
    }
    if (suite == L"vp")
        modes = current ? std::vector<int>{2, 6, 7, 8, 9, 10, 11, 2} : std::vector<int>{2};
    select(regression ? 1 : 6);
    pump(120);
    unsigned previous = 0;
    for (int mode : modes)
    {
        select(mode);
        pump(120);
        // DX9 captures a swap-chain back buffer. Repaint the entire queue
        // with the selected mode before comparing paused frames.
        if (regression)
        {
            for (int n = 0; n < 4; ++n)
            {
                vr->SetSettings(cfg);
                pump(30);
            }
        }
        void *dib = nullptr;
        unsigned size = 0;
        CHECK(ex->Flt_GetBin("displayedImage", &dib, &size));
        auto head = (BITMAPINFOHEADER *)dib;
        printf("capture %ldx%ld %u bpp\n", head->biWidth, head->biHeight, head->biBitCount);
        if (head->biWidth != w || abs(head->biHeight) != h || head->biBitCount != 32)
            throw E_FAIL;
        std::wstring path = std::wstring(argv[7]) + std::to_wstring(mode) + L".dib";
        if (!std::ofstream(path.c_str(), std::ios::binary).write((char *)dib, size))
            throw E_FAIL;
        LocalFree(dib);
        if (current && suite != L"dx9")
        {
            auto count = info().first;
            if (regression && ((count != previous) != (mode >= 6 && (suite == L"cnn" || suite == L"vp"))))
                throw E_FAIL;
            previous = count;
        }
    }
    if (seconds != 0)
    {
        CHECK(ctl->Run());
        for (int mode : {2, 6, 7, 8, 9, 10, 11})
        {
            select(mode);
            CHECK(seek->SetPositions(&target, AM_SEEKING_AbsolutePositioning, nullptr,
                                     AM_SEEKING_NoPositioning));
            pump(1800);
            Load load;
            auto [a, d] = info();
            int f0, f1, l0, l1;
            CHECK(qp->get_FramesDrawn(&f0));
            CHECK(qp->get_FramesDroppedInRenderer(&l0));
            auto start = std::chrono::steady_clock::now();
            pump(abs(seconds) * 1000);
            double dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            CHECK(qp->get_FramesDrawn(&f1));
            CHECK(qp->get_FramesDroppedInRenderer(&l1));
            auto [b, e] = info();
            printf("mode %d frames %d fps %.2f dropped %d fielddrop %d CNN %u ", mode, f1 - f0,
                   (f1 - f0) / dt, l1 - l0, int(e - d), b - a);
            load.report();
            if (f1 <= f0 || (mode >= 6 && b == a && (w > int(sz) || h > int(sz >> 32))))
                throw E_FAIL;
        }
        select(2);
        pump(300);
        info();
    }
    CHECK(ctl->Stop());
    page->Deactivate();
    page->SetObjects(0, nullptr);
    page->SetPageSite(nullptr);
    puts("PASS");
    return 0;
}
catch (HRESULT hr)
{
    printf("ERROR %08lX\n", hr);
    return 2;
}
