// Runs the renderer's own CFieldMatcher on raw interlaced video, without DirectShow.
// matcher.exe nv12|p010 tff|bff|prog|list W H in.yuv [out.yuv]     prog: all frames are marked as progressive
//   list: in.yuv.txt has a line for each frame, "prog", "tff" or "bff" and for how many fields it is shown
//   prints for each frame the combed and strongly combed blocks of both field pairs, the number of fields of each film picture or 0,
//   how the picture of this frame is made (0 none, 1 from this frame, 2 with the frame before), whether its fields match, and its time
//   in fields after the begin of the frame, and whether the frames count as whole pictures. Writes the pictures.
// Set D3D_DEBUG to fail on any message of the D3D11 debug layer.
#include "../../Source/stdafx.h"
#include "../../Source/Helper.h"
#include "../../Source/DX11Helper.h"
#define class struct // for the counts
#define private public
#include "../../Source/FieldMatcher.h"
#undef private
#undef class
#include "../../Source/FieldMatcher.cpp"
#include <cstdio>
#include <fstream>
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

// Film pictures that are shown for 3 and 2 fields have to become even with the same times as in interlaced frames, anything else has
// to keep its times.
void checkPulldown()
{
    auto run = [](std::vector<int> pattern, double field, double rounding, auto check)
    {
        CPulldownTimes times;
        double begin = 1e7;
        for (int i = 0; i < 50; begin += field * pattern[i++ % pattern.size()])
        {
            const auto time = REFERENCE_TIME(std::round(begin / rounding) * rounding);
            times.Add(time);
            times.Add(time); // delivered again
            if (!check(i, begin, times))
            {
                printf("pulldown: wrong at picture %d of the pattern that begins with %d fields\n", i, pattern[0]);
                throw E_FAIL;
            }
        }
    };
    const double ntsc = 1e7 * 1001 / 60000;
    const auto never = [](int, double, const CPulldownTimes &t) { return !t.Found(); };
    const auto unknown = [](int, double, const CPulldownTimes &t) { return !t.Found() && !t.Duration(); };
    for (double rounding : {1., 1e4}) // some files have time stamps of 1 ms
    {
        for (double field : {ntsc, 1e7 / 60, 1e7 / 50})
            for (int first : {3, 2})
                run({first, 5 - first}, field, rounding, [&](int i, double begin, const CPulldownTimes &t)
                {
                    const double even = 1e7 + (i * 2.5 + (first == 3 ? 1 : .5)) * field;
                    const int before = (i + (first == 3)) % 2 ? 2 : 3;
                    return t.Found() == (i > 2) && (!i || (t.Fields() == before && std::abs(t.FieldDuration() - field) < 200))
                        && (i < 3 || (std::abs(begin + t.Delay() - even) <= rounding + 200 && t.Delay() + t.NextDelay() == t.FieldDuration() + t.FieldDuration() / 2
                                      && t.Position() == (before == 3 ? 3 : 0) && std::abs(t.Duration() - 2.5 * field) < 500));
                });
        for (double field : {ntsc, 1e7 / 60, 1e7 / 50})
            run({2}, field, rounding, [&](int i, double, const CPulldownTimes &t)
                { return !t.Found() && (i < 2 ? !t.Duration() : std::abs(t.Duration() - 2 * field) < 400); });
        run({3}, ntsc, rounding, never);
        for (const auto &pattern : std::vector<std::vector<int>>{{1}, {4, 6}})
            run(pattern, ntsc, rounding, unknown);
        run({5}, ntsc / 2, rounding, unknown); // even film
    }
}

int main(int argc, char **argv)
try
{
    checkPulldown();
    if (argc < 6)
    {
        puts("matcher nv12|p010 tff|bff|prog|list W H in.yuv [out.yuv]");
        return 1;
    }
    const DXGI_FORMAT format = strcmp(argv[1], "p010") ? DXGI_FORMAT_NV12 : DXGI_FORMAT_P010;
    const auto order = !strcmp(argv[2], "prog") ? D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE
                       : strcmp(argv[2], "bff") ? D3D11_VIDEO_FRAME_FORMAT_INTERLACED_TOP_FIELD_FIRST
                                                : D3D11_VIDEO_FRAME_FORMAT_INTERLACED_BOTTOM_FIELD_FIRST;
    const UINT w = atoi(argv[3]), h = atoi(argv[4]), pitch = w * (format == DXGI_FORMAT_P010 ? 2 : 1);
    const bool debug = getenv("D3D_DEBUG") != nullptr;
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    CComPtr<ID3D11Device> device;
    CComPtr<ID3D11DeviceContext> ctx;
    CHECK(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, debug ? D3D11_CREATE_DEVICE_DEBUG : 0, &level, 1,
                            D3D11_SDK_VERSION, &device, nullptr, &ctx));

    // A decoder hands over one slice of an array that may be larger than the picture.
    D3D11_TEXTURE2D_DESC desc = {w, h + 8, 1, 3, format, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_DECODER};
    CComPtr<ID3D11Texture2D> source, upload, download;
    CHECK(device->CreateTexture2D(&desc, nullptr, &source));
    desc = {w, h, 1, 1, format, {1, 0}, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_WRITE};
    CHECK(device->CreateTexture2D(&desc, nullptr, &upload));
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    CHECK(device->CreateTexture2D(&desc, nullptr, &download));

    std::ifstream in(argv[5], std::ios::binary);
    std::ofstream out;
    if (argc > 6)
        out.open(argv[6], std::ios::binary);
    std::vector<char> data(size_t(pitch) * h * 3 / 2);
    std::ifstream list;
    if (!strcmp(argv[2], "list"))
        list.open(std::string(argv[5]) + ".txt");
    CFieldMatcher matcher;
    CPulldownTimes times;
    const REFERENCE_TIME duration = 333667;
    double waited = 0;
    int count = 0, fields = 0;
    for (; in.read(data.data(), data.size()); count++)
    {
        auto mark = count % 4 == 3 ? D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE : order;
        const REFERENCE_TIME time = fields * duration / 2;
        std::string name;
        int shown = 2;
        if (list.is_open())
        {
            if (!(list >> name >> shown))
                throw E_FAIL;
            mark = name == "prog" ? D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE
                   : name == "tff" ? D3D11_VIDEO_FRAME_FORMAT_INTERLACED_TOP_FIELD_FIRST
                                   : D3D11_VIDEO_FRAME_FORMAT_INTERLACED_BOTTOM_FIELD_FIRST;
        }
        fields += shown;
        times.Add(time);

        D3D11_MAPPED_SUBRESOURCE map{};
        CHECK(ctx->Map(upload, 0, D3D11_MAP_WRITE, 0, &map));
        for (UINT y = 0; y < h * 3 / 2; y++)
            memcpy((char *)map.pData + y * map.RowPitch, data.data() + y * pitch, pitch);
        ctx->Unmap(upload, 0);
        const UINT slice = count % 3;
        ctx->CopySubresourceRegion(source, slice, 0, 0, 0, upload, 0, nullptr);
        ctx->Flush();

        LARGE_INTEGER begin, end, frequency;
        QueryPerformanceCounter(&begin);
        CHECK(matcher.Add(device, ctx, source, slice, w, h, mark, time, duration, times));
        if (matcher.IsResultNeeded())
            CHECK(matcher.Wait(ctx, UINT64_MAX));
        QueryPerformanceCounter(&end);
        QueryPerformanceFrequency(&frequency);
        waited += 1000.0 * (end.QuadPart - begin.QuadPart) / frequency.QuadPart;
        // The same frame again, as after a pause.
        if (matcher.Add(device, ctx, source, slice, w, h, order, time, duration, times) != S_FALSE)
            throw E_FAIL;

        UINT counts[4] = {};
        if (count)
        {
            CHECK(ctx->Map(matcher.m_results[matcher.m_result], 0, D3D11_MAP_READ, 0, &map));
            memcpy(counts, map.pData, sizeof(counts));
            ctx->Unmap(matcher.m_results[matcher.m_result], 0);
        }
        const auto &cadence = matcher.Cadence();
        const int picture = cadence.Picture();
        printf("%u %u %u %u %g %d %d %g %d\n", counts[0], counts[1], counts[2], counts[3], cadence.Locked() ? cadence.Fields() : 0, picture,
               picture && cadence.IsClean(), picture ? cadence.Start() : 0, matcher.WholeFrames());
        // The renderer takes the times of whole pictures from here.
        if (matcher.WholeFrames() && times.Found() && std::abs(double(times.Delay()) / times.FieldDuration() - cadence.Start()) > .001)
            throw E_FAIL;
        if (!picture)
        {
            if (matcher.Weave(ctx) != E_UNEXPECTED)
                throw E_FAIL;
        }
        else if (count)
            CHECK(matcher.Weave(ctx));
        if (picture && out.is_open())
        {
            ctx->CopyResource(download, matcher.Picture());
            CHECK(ctx->Map(download, 0, D3D11_MAP_READ, 0, &map));
            for (UINT y = 0; y < h * 3 / 2; y++)
                out.write((char *)map.pData + y * map.RowPitch, pitch);
            ctx->Unmap(download, 0);
        }
        CHECK(matcher.Wait(ctx, UINT64_MAX)); // before the next frame, as usual
        if (matcher.m_pending)
            throw E_FAIL;
    }
    printf("%d frames, %.3f ms each with the wait for the GPU\n", count, waited / std::max(count, 1));

    // A jump in time or the other field order starts over.
    if (count)
    {
        const auto tff = D3D11_VIDEO_FRAME_FORMAT_INTERLACED_TOP_FIELD_FIRST, bff = D3D11_VIDEO_FRAME_FORMAT_INTERLACED_BOTTOM_FIELD_FIRST;
        REFERENCE_TIME time = fields * duration / 2 + 5 * duration;
        auto add = [&](D3D11_VIDEO_FRAME_FORMAT mark, UINT expected)
        {
            times.Add(time);
            CHECK(matcher.Add(device, ctx, source, 0, w, h, mark, time, duration, times));
            if (matcher.Cadence().Locked() || matcher.m_count != expected)
                throw E_FAIL;
            time += duration;
        };
        add(tff, 1);
        add(bff, 1);
        // A frame that is shown for 3 fields changes the order.
        add(bff, 2);
        time += duration / 2;
        add(tff, 2);

        // Results that are never waited for: none may get lost or go to another frame.
        for (int i = 0; i < 20; i++)
        {
            add(tff, 2);
            if (matcher.m_pending < 1 || matcher.m_pending > 4 || matcher.m_fields[matcher.m_result] != matcher.Cadence().Field())
                throw E_FAIL;
        }
        if (matcher.Wait(ctx, 0) == S_FALSE && !matcher.m_pending)
            throw E_FAIL;
        CHECK(matcher.Wait(ctx, UINT64_MAX));
    }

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
