// Runs the renderer's own CFieldMatcher on raw interlaced video, without DirectShow.
// matcher.exe nv12|p010 tff|bff|prog W H in.yuv [out.yuv]     prog: all frames are marked as progressive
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

// Film pictures that are shown for 3 and 2 fields have to become even, anything else has to keep its times.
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
    for (double rounding : {1., 1e4}) // some files have time stamps of 1 ms
    {
        for (double field : {ntsc, 1e7 / 60, 1e7 / 50})
            for (int first : {3, 2})
                run({first, 5 - first}, field, rounding, [&](int i, double begin, const CPulldownTimes &t)
                {
                    const double even = 1e7 + (i * 2.5 + (first == 3 ? .5 : 0)) * field;
                    return t.Found() == (i > 2) && (i < 3 || (std::abs(begin + t.Delay() - even) <= 2 * rounding && t.Delay() >= 0
                                                              && std::abs(t.Duration() - 2.5 * field) <= 2 * rounding));
                });
        for (const auto &pattern : std::vector<std::vector<int>>{{1}, {2}, {3}, {4, 6}})
            run(pattern, ntsc, rounding, never);
        run({5}, ntsc / 2, rounding, never); // even film
    }
}

int main(int argc, char **argv)
try
{
    checkPulldown();
    if (argc < 6)
    {
        puts("matcher nv12|p010 tff|bff|prog W H in.yuv [out.yuv]");
        return 1;
    }
    const DXGI_FORMAT format = strcmp(argv[1], "p010") ? DXGI_FORMAT_NV12 : DXGI_FORMAT_P010;
    const auto order = !strcmp(argv[2], "prog") ? D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE
                       : strcmp(argv[2], "bff") ? D3D11_VIDEO_FRAME_FORMAT_INTERLACED_TOP_FIELD_FIRST
                                                : D3D11_VIDEO_FRAME_FORMAT_INTERLACED_BOTTOM_FIELD_FIRST;
    const auto otherOrder = strcmp(argv[2], "bff") ? D3D11_VIDEO_FRAME_FORMAT_INTERLACED_BOTTOM_FIELD_FIRST
                                                   : D3D11_VIDEO_FRAME_FORMAT_INTERLACED_TOP_FIELD_FIRST;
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
    CFieldMatcher matcher;
    const REFERENCE_TIME duration = 333667;
    double waited = 0;
    int count = 0;
    for (; in.read(data.data(), data.size()); count++)
    {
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
        CHECK(matcher.Add(device, ctx, source, slice, w, h, count % 4 == 3 ? D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE : order, count * duration, duration));
        QueryPerformanceCounter(&end);
        QueryPerformanceFrequency(&frequency);
        waited += 1000.0 * (end.QuadPart - begin.QuadPart) / frequency.QuadPart;
        // The same frame again, as after a pause.
        if (matcher.Add(device, ctx, source, slice, w, h, order, count * duration, duration) != S_FALSE)
            throw E_FAIL;

        UINT counts[4] = {};
        if (count)
        {
            CHECK(ctx->Map(matcher.m_staging, 0, D3D11_MAP_READ, 0, &map));
            memcpy(counts, map.pData, sizeof(counts));
            ctx->Unmap(matcher.m_staging, 0);
        }
        const auto &cadence = matcher.Cadence();
        const int picture = cadence.Picture();
        printf("%u %u %u %u %g %d %d %g %d\n", counts[0], counts[1], counts[2], counts[3], cadence.Locked() ? cadence.Fields() : 0, picture,
               picture && cadence.IsClean(), picture ? cadence.Start() : 0, matcher.WholeFrames());
        if (!picture)
        {
            if (matcher.Weave(ctx) != E_UNEXPECTED)
                throw E_FAIL;
            continue;
        }
        CHECK(matcher.Weave(ctx));
        if (out.is_open())
        {
            ctx->CopyResource(download, matcher.Picture());
            CHECK(ctx->Map(download, 0, D3D11_MAP_READ, 0, &map));
            for (UINT y = 0; y < h * 3 / 2; y++)
                out.write((char *)map.pData + y * map.RowPitch, pitch);
            ctx->Unmap(download, 0);
        }
    }
    printf("%d frames, %.3f ms each with the wait for the GPU\n", count, waited / std::max(count, 1));

    // A jump in time or the other field order starts over.
    if (count)
    {
        CHECK(matcher.Add(device, ctx, source, 0, w, h, order, (count + 5) * duration, duration));
        if (matcher.Cadence().Locked() || matcher.m_count != 1)
            throw E_FAIL;
        CHECK(matcher.Add(device, ctx, source, 1, w, h, otherOrder, (count + 6) * duration, duration));
        if (matcher.m_count != 1)
            throw E_FAIL;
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
