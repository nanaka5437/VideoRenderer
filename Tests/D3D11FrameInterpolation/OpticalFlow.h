#pragma once
#include "nvOpticalFlowD3D11.h"

struct OpticalFlow
{
    OpticalFlow() = default;
    OpticalFlow(const OpticalFlow &) = delete;
    OpticalFlow &operator=(const OpticalFlow &) = delete;
    HMODULE dll{};
    NV_OF_D3D11_API_FUNCTION_LIST api{};
    NvOFHandle session{};
    Tex inputs[2], outputs[2];
    NvOFGPUBufferHandle src[2]{}, dst[2]{};
    Shader pack, unpack;
    UINT width{}, height{};
    ~OpticalFlow()
    {
        for (auto r : dst)
            if (r)
                api.nvOFUnregisterResourceD3D11(r);
        for (auto r : src)
            if (r)
                api.nvOFUnregisterResourceD3D11(r);
        if (session)
            api.nvOFDestroy(session);
        if (dll)
            FreeLibrary(dll);
    }
    static void check(NV_OF_STATUS s, const char *stage)
    {
        if (s != NV_OF_SUCCESS)
        {
            fprintf(stderr, "NVOF %s: status %d\n", stage, int(s));
            throw E_FAIL;
        }
    }
    void init(UINT w, UINT h)
    {
        width = w;
        height = h;
        dll = LoadLibraryExW(L"nvofapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!dll)
            throw HRESULT_FROM_WIN32(GetLastError());
        auto create = std::bit_cast<decltype(&NvOFAPICreateInstanceD3D11)>(
            GetProcAddress(dll, "NvOFAPICreateInstanceD3D11"));
        if (!create)
            throw E_NOINTERFACE;
        check(create(NV_OF_API_VERSION, &api), "API");
        check(api.nvCreateOpticalFlowD3D11(device.Get(), ctx.Get(), &session), "session");
        NV_OF_INIT_PARAMS p{};
        p.width = w;
        p.height = h;
        p.mode = NV_OF_MODE_OPTICALFLOW;
        p.outGridSize = NV_OF_OUTPUT_VECTOR_GRID_SIZE_4;
#ifdef OFA_FAST
        p.perfLevel = NV_OF_PERF_LEVEL_FAST;
#else
        p.perfLevel = NV_OF_PERF_LEVEL_MEDIUM;
#endif
        p.predDirection = NV_OF_PRED_DIRECTION_BOTH;
        p.inputBufferFormat = NV_OF_BUFFER_FORMAT_NV12;
        check(api.nvOFInit(session, &p), "init");
        for (int i = 0; i < 2; i++)
        {
            D3D11_TEXTURE2D_DESC desc{w,
                                      h,
                                      1,
                                      1,
                                      DXGI_FORMAT_NV12,
                                      {1, 0},
                                      D3D11_USAGE_DEFAULT,
                                      D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE};
            // Private resources produced stale flow on RTX A4000 (621.47). Share across engines.
            desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED;
            Bytes neutral(size_t(w) * h * 3 / 2, 128);
            D3D11_SUBRESOURCE_DATA initData{neutral.data(), w, 0};
            CHECK(device->CreateTexture2D(&desc, &initData, &inputs[i].data));
            D3D11_UNORDERED_ACCESS_VIEW_DESC view{};
            view.Format = DXGI_FORMAT_R8_UNORM;
            view.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
            CHECK(device->CreateUnorderedAccessView(inputs[i].data.Get(), &view, &inputs[i].uav));
            check(api.nvOFRegisterResourceD3D11(session, inputs[i].data.Get(), &src[i]), "input");
            D3D11_TEXTURE2D_DESC od{divUp(w, 4),
                                    divUp(h, 4),
                                    1,
                                    1,
                                    DXGI_FORMAT_R16G16_SINT,
                                    {1, 0},
                                    D3D11_USAGE_DEFAULT,
                                    D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS,
                                    0,
                                    D3D11_RESOURCE_MISC_SHARED};
            CHECK(device->CreateTexture2D(&od, nullptr, &outputs[i].data));
            CHECK(device->CreateShaderResourceView(outputs[i].data.Get(), nullptr, &outputs[i].srv));
            check(api.nvOFRegisterResourceD3D11(session, outputs[i].data.Get(), &dst[i]), "output");
        }
        pack = compile("packLuma");
        unpack = compile("unpackFlow");
        printf("NVOF D3D11 bidirectional grid 4 preset=%d\n", int(p.perfLevel));
    }
    void run(const Tex &a, const Tex &b, Tex &mv)
    {
        dispatch(pack, divUp(width, 16), divUp(height, 16), a, b, nullptr, &inputs[0], &inputs[1], nullptr);
        NV_OF_EXECUTE_INPUT_PARAMS in{};
        in.inputFrame = src[0];
        in.referenceFrame = src[1];
        in.disableTemporalHints = NV_OF_TRUE;
        NV_OF_EXECUTE_OUTPUT_PARAMS out{};
        out.outputBuffer = dst[0];
        out.bwdOutputBuffer = dst[1];
        check(api.nvOFExecute(session, &in, &out), "execute");
        dispatch(unpack, divUp(width, 64), divUp(height, 64), outputs[0], outputs[1], nullptr, nullptr,
                 nullptr, &mv);
    }
};
