#include "stdafx.h"
#include "IVideoRenderer.h"
#include "CnnUpscaler.h"
#include "cnn_lite.h"
#include "cnn_tv.h"
#include "cnn_adaptive.h"
#include "cnn_combine.h"

namespace {
#include "CnnModels/weights.h"
#include "CnnModels/broadcast.h"
#include "CnnModels/adaptive.h"
static_assert(sizeof(weights)==168*16 && sizeof(broadcastWeights)==623*16 && sizeof(adaptiveWeights)==253*16);
}

void CCnnUpscaler::Reset() {
    m_compute.Release();
    m_combine.Release();
    m_linear.Release();
    for (auto& p : m_params) p.Release();
    m_result.Release();
    m_output.Release();
    m_width = m_height = 0;
    m_model = -1;
    m_status = S_FALSE;
}

HRESULT CCnnUpscaler::Init(ID3D11Device* device, int model) {
    if (device->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0) return E_NOINTERFACE;
    const bool tv = model == UPSCALE_CnnBroadcast;
    const bool adaptive = model == UPSCALE_CnnAdaptive;
    const BYTE* code = tv ? cnn_tv : adaptive ? cnn_adaptive : cnn_lite;
    SIZE_T length = tv ? sizeof(cnn_tv) : adaptive ? sizeof(cnn_adaptive) : sizeof(cnn_lite);
    HRESULT hr = device->CreateComputeShader(code,length,nullptr,&m_compute);
    if (FAILED(hr)) return hr;
    hr = device->CreatePixelShader(cnn_combine,sizeof(cnn_combine),nullptr,&m_combine);
    if (FAILED(hr)) { m_compute.Release(); return hr; }
    D3D11_SAMPLER_DESC sampler{};
    sampler.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sampler.MaxLOD = D3D11_FLOAT32_MAX;
    hr = device->CreateSamplerState(&sampler,&m_linear);
    if (FAILED(hr)) { m_compute.Release(); m_combine.Release(); return hr; }

    auto upload = [&](auto& values, int index) {
        D3D11_BUFFER_DESC desc{sizeof(values), D3D11_USAGE_IMMUTABLE, D3D11_BIND_CONSTANT_BUFFER};
        D3D11_SUBRESOURCE_DATA data{values};
        return device->CreateBuffer(&desc,&data,&m_params[index]);
    };
    hr = tv ? upload(broadcastWeights,0) : upload(weights,0);
    if (SUCCEEDED(hr) && adaptive) hr = upload(adaptiveWeights,1);
    if (FAILED(hr)) {
        m_compute.Release();
        m_combine.Release();
        m_linear.Release();
        for (auto& p : m_params) p.Release();
    }
    return hr;
}

HRESULT CCnnUpscaler::Allocate(ID3D11Device* device, UINT width, UINT height) {
    m_output.Release();
    m_result.Release();
    m_width = width;
    m_height = height;
    D3D11_TEXTURE2D_DESC desc{2*width,2*height,1,1,DXGI_FORMAT_R32_FLOAT,{1,0},
        D3D11_USAGE_DEFAULT,D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE};
    CComPtr<ID3D11Texture2D> tex;
    HRESULT hr = device->CreateTexture2D(&desc,nullptr,&tex);
    if (FAILED(hr)) return hr;
    hr = device->CreateShaderResourceView(tex,nullptr,&m_result);
    if (FAILED(hr)) return hr;
    hr = device->CreateUnorderedAccessView(tex,nullptr,&m_output);
    if (FAILED(hr)) {
        m_result.Release();
    }
    return hr;
}

HRESULT CCnnUpscaler::Bind(ID3D11Device* device, ID3D11DeviceContext* ctx, int model,
                          ID3D11ShaderResourceView* input, UINT width, UINT height) {
    if (m_model != model) {
        Reset();
        m_model = model;
        m_status = Init(device,model);
    }
    if (FAILED(m_status)) return m_status;
    if (m_width != width || m_height != height) {
        HRESULT hr = Allocate(device,width,height);
        if (FAILED(hr)) return hr;
    }
    if (!m_output || !input) return E_FAIL;

    ctx->OMSetRenderTargets(0,nullptr,nullptr);
    ctx->CSSetShader(m_compute,nullptr,0);
    ID3D11Buffer* buffers[] = {m_params[0],m_params[1]};
    ctx->CSSetConstantBuffers(0,2,buffers);
    ctx->CSSetShaderResources(0,1,&input);
    ctx->CSSetUnorderedAccessViews(0,1,&m_output.p,nullptr);
    ctx->Dispatch((width+15)/16,(height+15)/16,1);
    ID3D11UnorderedAccessView* none = nullptr;
    ID3D11ShaderResourceView* empty = nullptr;
    ID3D11Buffer* clear[2]{};
    ctx->CSSetUnorderedAccessViews(0,1,&none,nullptr);
    ctx->CSSetShaderResources(0,1,&empty);
    ctx->CSSetConstantBuffers(0,2,clear);
    ctx->CSSetShader(nullptr,nullptr,0);
    ctx->PSSetShaderResources(1,1,&m_result.p);
    ctx->PSSetSamplers(1,1,&m_linear.p);
    return S_OK;
}

void CCnnUpscaler::Unbind(ID3D11DeviceContext* ctx) {
    ID3D11ShaderResourceView* empty = nullptr;
    ID3D11SamplerState* sampler = nullptr;
    ctx->PSSetShaderResources(1,1,&empty);
    ctx->PSSetSamplers(1,1,&sampler);
}
