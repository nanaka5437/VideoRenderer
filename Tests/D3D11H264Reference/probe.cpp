// Standalone D3D11 H.264 VLD external-reference test. One-time I-frame setup.
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <initguid.h>
#include <dxva.h>
#include <wrl/client.h>
#include <algorithm>
#include <cstdio>
#include <vector>
using Microsoft::WRL::ComPtr;
using Bytes = std::vector<BYTE>;
constexpr UINT W = 256, H = 256;

#define CHECK(call)                                                                                          \
    do                                                                                                       \
    {                                                                                                        \
        HRESULT hr_ = (call);                                                                                \
        if (hr_ != S_OK)                                                                                     \
        {                                                                                                    \
            printf("%s: %08lX\n", #call, hr_);                                                               \
            throw hr_;                                                                                       \
        }                                                                                                    \
    } while (0)

struct Bits
{
    Bytes data;
    unsigned pos = 0;
    void put(unsigned n, unsigned v)
    {
        while (n)
        {
            if (!(pos % 8))
                data.push_back(0);
            data.back() |= ((v >> --n) & 1) << (7 - pos++ % 8);
        }
    }
    void ue(unsigned v)
    {
        unsigned n = 0;
        for (unsigned t = ++v; t > 1; t >>= 1)
            ++n;
        put(n, 0);
        put(n + 1, v);
    }
    void se(int v)
    {
        ue(v > 0 ? 2 * v - 1 : -2 * v);
    }
};

Bytes prime(int k)
{
    Bits s;
    s.ue(0);
    s.ue(2);
    s.ue(0);
    s.put(4, k);
    if (!k)
        s.ue(0);
    s.put(4, k * 4);
    s.put(k ? 1 : 2, 0);
    s.se(0);
    s.ue(1);
    for (UINT i = 0; i < W * H / 256; ++i)
    {
        s.ue(3);
        s.ue(0);
        s.se(0);
        s.put(1, 1);
    }
    s.put(1, 1);
    Bytes out{0, 0, 1, BYTE(k ? 0x61 : 0x65)};
    out.insert(out.end(), s.data.begin(), s.data.end());
    out.resize((out.size() + 127) & ~size_t(127));
    return out;
}

Bytes slice(int a, int b, int bias, int dx)
{
    Bits s;
    s.ue(0);
    s.ue(1);
    s.ue(0); // first MB, B, PPS 0
    s.put(4, 2);
    s.put(4, 2); // frame_num, POC between 0 and 4
    s.put(1, 1);
    s.put(3, 0); // spatial direct, default counts and lists
    s.ue(4);
    s.ue(0); // luma/chroma denominators
    for (int weight : {a, b})
    {
        s.put(1, 1);
        s.se(weight);
        s.se(bias);
        s.put(1, 0);
    }
    s.se(0);
    s.ue(1); // QP delta, disable deblocking
    for (UINT i = 0; i < W * H / 256; ++i)
    {
        s.ue(0);
        s.ue(3); // no skip, B_Bi_16x16
        s.se(0);
        s.se(0);
        s.se(i == 0 ? dx * 4 : 0);
        s.se(0); // Subsequent MBs predict the same MV.
        s.ue(0); // no residual
    }
    s.put(1, 1);
    Bytes out{0, 0, 1, 1}; // non-reference slice
    unsigned zeros = 0;
    for (BYTE v : s.data)
    {
        if (zeros >= 2 && v <= 3)
        {
            out.push_back(3);
            zeros = 0;
        }
        out.push_back(v);
        zeros = v ? 0 : zeros + 1;
    }
    out.resize((out.size() + 127) & ~size_t(127));
    return out;
}

int main(int argc, char **argv)
try
{
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    CHECK(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                            nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx));
    ComPtr<IDXGIDevice> dx;
    ComPtr<IDXGIAdapter> adapter;
    CHECK(dev.As(&dx));
    CHECK(dx->GetAdapter(&adapter));
    DXGI_ADAPTER_DESC ad{};
    CHECK(adapter->GetDesc(&ad));
    printf("%ls %ux%u NV12\n", ad.Description, W, H);
    ComPtr<ID3D11VideoDevice> vd;
    ComPtr<ID3D11VideoContext> vc;
    CHECK(dev.As(&vd));
    CHECK(ctx.As(&vc));
    D3D11_VIDEO_DECODER_DESC desc{D3D11_DECODER_PROFILE_H264_VLD_NOFGT, W, H, DXGI_FORMAT_NV12};
    UINT count = 0;
    CHECK(vd->GetVideoDecoderConfigCount(&desc, &count));
    ComPtr<ID3D11VideoDecoder> decoder;
    for (UINT i = 0; i < count; ++i)
    {
        D3D11_VIDEO_DECODER_CONFIG cfg{};
        CHECK(vd->GetVideoDecoderConfig(&desc, i, &cfg));
        if (cfg.ConfigBitstreamRaw == 2 && cfg.guidConfigBitstreamEncryption == DXVA_NoEncrypt)
        {
            CHECK(vd->CreateVideoDecoder(&desc, &cfg, &decoder));
            break;
        }
    }
    if (!decoder)
    {
        puts("No H.264 short-slice configuration");
        return 2;
    }

    D3D11_TEXTURE2D_DESC td{W, H, 1, 3, DXGI_FORMAT_NV12, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_DECODER};
    ComPtr<ID3D11Texture2D> pool, external[2], readback;
    CHECK(dev->CreateTexture2D(&td, nullptr, &pool));
    ComPtr<ID3D11VideoDecoderOutputView> views[3];
    for (UINT i = 0; i < 3; ++i)
    {
        D3D11_VIDEO_DECODER_OUTPUT_VIEW_DESC v{desc.Guid, D3D11_VDOV_DIMENSION_TEXTURE2D, {i}};
        CHECK(vd->CreateVideoDecoderOutputView(pool.Get(), &v, &views[i]));
    }
    td.ArraySize = 1;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    for (auto &t : external)
        CHECK(dev->CreateTexture2D(&td, nullptr, &t));
    td.BindFlags = 0;
    td.Usage = D3D11_USAGE_STAGING;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    CHECK(dev->CreateTexture2D(&td, nullptr, &readback));

    DXVA_PicParams_H264 p{};
    p.wFrameWidthInMbsMinus1 = W / 16 - 1;
    p.wFrameHeightInMbsMinus1 = H / 16 - 1;
    p.CurrPic.bPicEntry = 2;
    p.num_ref_frames = 2;
    p.chroma_format_idc = p.weighted_bipred_idc = p.MbsConsecutiveFlag = 1;
    p.frame_mbs_only_flag = p.direct_8x8_inference_flag = p.ContinuationFlag = 1;
    p.deblocking_filter_control_present_flag = 1;
    p.Reserved16Bits = 3;
    memset(p.RefFrameList, 0xff, sizeof(p.RefFrameList));
    p.RefFrameList[0].bPicEntry = 0;
    p.RefFrameList[1].bPicEntry = 1;
    p.FrameNumList[1] = 1;
    p.frame_num = 2;
    p.CurrFieldOrderCnt[0] = p.CurrFieldOrderCnt[1] = 2;
    p.FieldOrderCntList[1][0] = p.FieldOrderCntList[1][1] = 4;
    p.UsedForReferenceFlags = 15;
    DXVA_Qmatrix_H264 q;
    memset(&q, 16, sizeof(q));
    bool ok = true;
    struct Case
    {
        int da, db, a, b, bias, dx;
    };
    const Case cases[] = {{0, 0, 24, 8, 0},
                          {61, 0, 24, 8, 0},
                          {61, 97, 24, 8, 0},
                          {61, 97, 32, -32, 13},
                          {61, 97, 16, 16, 0, 1}};
    D3D11_QUERY_DESC query{D3D11_QUERY_EVENT, 0};
    ComPtr<ID3D11Query> done;
    CHECK(dev->CreateQuery(&query, &done));
    bool cold = argc > 1 && !strcmp(argv[1], "--cold");
    bool stress = argc > 1 && !strcmp(argv[1], "--stress");
    if (argc > 1 && !cold && !stress)
    {
        puts("probe [--cold|--stress]");
        return 2;
    }
    const int total = stress ? 100 : int(std::size(cases));
    printf("init=%s B frames=%d sync=event\n", cold ? "none" : "IDR+I", total);
    auto normal = p;
    for (int step = cold ? 0 : -2; step < total; ++step)
    {
        auto c = cases[std::max(0, step) % std::size(cases)];
        if (stress && step >= 0)
        {
            c.da += 17 * step;
            c.db += 29 * step;
        }
        p = normal;
        p.StatusReportFeedbackNumber = step + 2;
        if (step < 0)
        {
            int k = step + 2;
            p.IntraPicFlag = p.RefPicFlag = 1;
            p.CurrPic.bPicEntry = BYTE(k);
            p.frame_num = USHORT(k);
            p.CurrFieldOrderCnt[0] = p.CurrFieldOrderCnt[1] = 4 * k;
            p.UsedForReferenceFlags = k ? 3 : 0;
            for (int j = k; j < 2; ++j)
                p.RefFrameList[j].bPicEntry = 255;
        }
        Bytes src[2] = {Bytes(W * H * 3 / 2, 128), Bytes(W * H * 3 / 2, 128)};
        for (UINT i = 0; i < W * H; ++i)
        {
            src[0][i] = BYTE(i % W + 3 * (i / W) + c.da);
            src[1][i] = BYTE(7 * (i % W) + 11 * (i / W) + c.db);
        }
        for (UINT k = 0; step >= 0 && k < 2; ++k)
        {
            ctx->UpdateSubresource(external[k].Get(), 0, nullptr, src[k].data(), W, 0);
            ctx->CopySubresourceRegion(pool.Get(), k, 0, 0, 0, external[k].Get(), 0, nullptr);
        }
        // Finish GPU copies before handing the surfaces to the video engine.
        if (step >= 0)
        {
            ctx->End(done.Get());
            ctx->Flush();
            auto start = GetTickCount64();
            HRESULT status;
            while ((status = ctx->GetData(done.Get(), nullptr, 0, 0)) == S_FALSE)
            {
                if (GetTickCount64() - start > 5000)
                    throw HRESULT_FROM_WIN32(ERROR_TIMEOUT);
                SwitchToThread();
            }
            CHECK(status);
        }
        auto bs = step < 0 ? prime(step + 2) : slice(c.a, c.b, c.bias, c.dx);
        DXVA_Slice_H264_Short sc{0, UINT(bs.size()), 0};
        ++p.StatusReportFeedbackNumber;
        CHECK(vc->DecoderBeginFrame(decoder.Get(), views[p.CurrPic.bPicEntry].Get(), 0, nullptr));
        D3D11_VIDEO_DECODER_BUFFER_DESC buffers[4]{};
        UINT n = 0;
        auto send = [&](D3D11_VIDEO_DECODER_BUFFER_TYPE type, const void *data, UINT size) {
            UINT cap;
            void *ptr;
            CHECK(vc->GetDecoderBuffer(decoder.Get(), type, &cap, &ptr));
            if (size <= cap)
                memcpy(ptr, data, size);
            CHECK(vc->ReleaseDecoderBuffer(decoder.Get(), type));
            if (size > cap)
                throw E_INVALIDARG;
            auto &d = buffers[n++];
            d.BufferType = type;
            d.DataSize = size;
            if (type == D3D11_VIDEO_DECODER_BUFFER_BITSTREAM ||
                type == D3D11_VIDEO_DECODER_BUFFER_SLICE_CONTROL)
                d.NumMBsInBuffer = W * H / 256;
        };
        send(D3D11_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS, &p, sizeof(p));
        send(D3D11_VIDEO_DECODER_BUFFER_INVERSE_QUANTIZATION_MATRIX, &q, sizeof(q));
        send(D3D11_VIDEO_DECODER_BUFFER_BITSTREAM, bs.data(), UINT(bs.size()));
        send(D3D11_VIDEO_DECODER_BUFFER_SLICE_CONTROL, &sc, sizeof(sc));
        CHECK(vc->SubmitDecoderBuffers(decoder.Get(), n, buffers));
        CHECK(vc->DecoderEndFrame(decoder.Get()));
        ctx->CopySubresourceRegion(readback.Get(), 0, 0, 0, 0, pool.Get(), p.CurrPic.bPicEntry, nullptr);
        D3D11_MAPPED_SUBRESOURCE map{};
        CHECK(ctx->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &map));
        int errors = 0, worst = 0;
        for (UINT i = 0; i < W * H; ++i)
        {
            int expected = std::clamp(
                ((c.a * src[0][i] + c.b * src[1][i + (i % W < W - 1 ? c.dx : 0)] + 16) >> 5) + c.bias, 0,
                255);
            if (step < 0)
                expected = 128;
            int got = static_cast<BYTE *>(map.pData)[(i / W) * map.RowPitch + i % W];
            if (got != expected)
            {
                if (!errors)
                    printf("first mismatch %u: %d vs expected %d\n", i, got, expected);
                ++errors;
                worst = std::max(worst, abs(got - expected));
            }
        }
        ctx->Unmap(readback.Get(), 0);
        if (step < 0)
            printf("Init surface %d Y=128 errors=%d/%u\n", step + 2, errors, W * H);
        else if (!stress || errors)
            printf("A+%d B+%d w=(%d,%d) bias=%d dx=%d Y errors=%d/%u max=%d\n", c.da, c.db, c.a, c.b, c.bias,
                   c.dx, errors, W * H, worst);
        ok &= !errors;
    }
    printf("B luma samples checked: %u\n", total * W * H);
    puts(ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
catch (HRESULT hr)
{
    printf("Aborted: %08lX\n", hr);
    return 2;
}
