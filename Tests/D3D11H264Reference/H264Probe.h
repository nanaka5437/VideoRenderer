#pragma once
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

struct H264Probe
{
    UINT W, H;
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D11VideoContext> vc;
    ComPtr<ID3D11VideoDecoder> decoder;
    ComPtr<ID3D11Texture2D> pool;
    std::vector<ComPtr<ID3D11VideoDecoderOutputView>> views;
    ComPtr<ID3D11Query> done;
    DXVA_PicParams_H264 normal{};
    DXVA_Qmatrix_H264 q{};
    UINT feedback = 0;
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

    H264Probe(UINT width, UINT height, UINT surfaces) : W(width), H(height), views(surfaces)
    {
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

        CHECK(dev.As(&vd));
        CHECK(ctx.As(&vc));
        D3D11_VIDEO_DECODER_DESC desc{D3D11_DECODER_PROFILE_H264_VLD_NOFGT, W, H, DXGI_FORMAT_NV12};
        UINT count = 0;
        CHECK(vd->GetVideoDecoderConfigCount(&desc, &count));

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
            throw E_NOINTERFACE;
        }

        D3D11_TEXTURE2D_DESC td{
            W, H, 1, surfaces, DXGI_FORMAT_NV12, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_DECODER};

        CHECK(dev->CreateTexture2D(&td, nullptr, &pool));

        for (UINT i = 0; i < surfaces; ++i)
        {
            D3D11_VIDEO_DECODER_OUTPUT_VIEW_DESC v{desc.Guid, D3D11_VDOV_DIMENSION_TEXTURE2D, {i}};
            CHECK(vd->CreateVideoDecoderOutputView(pool.Get(), &v, &views[i]));
        }
        auto &p = normal;
        p.wFrameWidthInMbsMinus1 = USHORT(W / 16 - 1);
        p.wFrameHeightInMbsMinus1 = USHORT(H / 16 - 1);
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

        memset(&q, 16, sizeof(q));
        D3D11_QUERY_DESC query{D3D11_QUERY_EVENT, 0};
        CHECK(dev->CreateQuery(&query, &done));
    }
    void waitGPU()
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
    void submit(int step, BYTE target, const Bytes &bs)
    {
        auto p = normal;
        p.CurrPic.bPicEntry = target;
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
        DXVA_Slice_H264_Short sc{0, UINT(bs.size()), 0};
        p.StatusReportFeedbackNumber = ++feedback;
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
    }
};
