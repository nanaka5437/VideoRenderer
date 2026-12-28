#include "stdafx.h"
#include "Helper.h"
#include "Anime4K.h"
#include "a4k_first.h"
#include "a4k_middle.h"
#include "a4k_restore.h"
#include "a4k_upscale.h"
#include "a4k_highest_x.h"
#include "a4k_highest_y.h"

namespace {
#include "Anime4KModels/weights.h"

constexpr UINT ROWS_FIRST  = 28;
constexpr UINT ROWS_MIDDLE = 73; // also the size of the buffers
constexpr UINT ROWS_LAST   = 57;

const float (*const NETWORK_WEIGHTS[])[4] = { anime4kRestore, anime4kRestoreSoft, anime4kUpscale, anime4kUpscaleDenoise };
static_assert(std::size(NETWORK_WEIGHTS) == CAnime4K::NETWORKS);

constexpr UINT ROWS = ROWS_FIRST + 6 * ROWS_MIDDLE + ROWS_LAST;
static_assert(std::size(anime4kRestore) == ROWS && std::size(anime4kRestoreSoft) == ROWS
	&& std::size(anime4kUpscale) == ROWS && std::size(anime4kUpscaleDenoise) == ROWS);
}

HRESULT CAnime4K::Surface::Create(ID3D11Device* device, DXGI_FORMAT format, UINT width, UINT height)
{
	srv.Release();
	uav.Release();
	const D3D11_TEXTURE2D_DESC desc = { width, height, 1, 1, format, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS };
	CComPtr<ID3D11Texture2D> texture;
	HRESULT hr = device->CreateTexture2D(&desc, nullptr, &texture);
	if (FAILED(hr)) return hr;
	hr = device->CreateShaderResourceView(texture, nullptr, &srv);
	if (FAILED(hr)) return hr;
	return device->CreateUnorderedAccessView(texture, nullptr, &uav);
}

void CAnime4K::Reset()
{
	for (auto& shader : m_shaders) shader.Release();
	for (auto& sampler : m_samplers) sampler.Release();
	for (auto& network : m_weights) {
		for (auto& buffer : network) buffer.Release();
	}
	m_options.Release();
	for (auto& layer : m_layers) layer = {};
	for (auto& highest : m_highest) highest = {};
	for (auto& result : m_results) {
		result.image.Release();
		result.uav.Release();
	}
	m_status = S_FALSE;
	m_width  = 0;
	m_height = 0;
}

HRESULT CAnime4K::Create(ID3D11Device* device)
{
	if (device->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0) return E_NOINTERFACE;

	const struct { const BYTE* code; SIZE_T size; } shaders[CS_COUNT] = {
		{ a4k_first,     sizeof(a4k_first) },
		{ a4k_middle,    sizeof(a4k_middle) },
		{ a4k_restore,   sizeof(a4k_restore) },
		{ a4k_upscale,   sizeof(a4k_upscale) },
		{ a4k_highest_x, sizeof(a4k_highest_x) },
		{ a4k_highest_y, sizeof(a4k_highest_y) },
	};
	HRESULT hr = S_OK;
	for (int i = 0; i < CS_COUNT; i++) {
		hr = device->CreateComputeShader(shaders[i].code, shaders[i].size, nullptr, &m_shaders[i]);
		if (FAILED(hr)) return hr;
	}
	for (int i = 0; i < 2; i++) {
		D3D11_SAMPLER_DESC sampler{};
		sampler.Filter = i ? D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT : D3D11_FILTER_MIN_MAG_MIP_POINT;
		sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
		sampler.ComparisonFunc = D3D11_COMPARISON_NEVER;
		sampler.MaxLOD = D3D11_FLOAT32_MAX;
		hr = device->CreateSamplerState(&sampler, &m_samplers[i]);
		if (FAILED(hr)) return hr;
	}
	const D3D11_BUFFER_DESC options = { 16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER };
	hr = device->CreateBuffer(&options, nullptr, &m_options);
	if (FAILED(hr)) return hr;
	for (auto& layer : m_layers) {
		hr = layer.Create(device, DXGI_FORMAT_R16G16B16A16_FLOAT, m_width, m_height);
		if (FAILED(hr)) return hr;
	}
	for (auto& highest : m_highest) {
		hr = highest.Create(device, DXGI_FORMAT_R16_FLOAT, m_width, m_height);
		if (FAILED(hr)) return hr;
	}
	return S_OK;
}

// Also creates the texture for the result.
HRESULT CAnime4K::CreateNetwork(ID3D11Device* device, Network network)
{
	const float (*rows)[4] = NETWORK_WEIGHTS[network];
	for (int i = 0; i <= LAYERS; i++) {
		const UINT count = i == 0 ? ROWS_FIRST : i == LAYERS ? ROWS_LAST : ROWS_MIDDLE;
		float values[ROWS_MIDDLE][4] = {};
		memcpy(values, rows, count * sizeof(values[0]));
		rows += count;
		const D3D11_BUFFER_DESC desc = { sizeof(values), D3D11_USAGE_IMMUTABLE, D3D11_BIND_CONSTANT_BUFFER };
		const D3D11_SUBRESOURCE_DATA data = { values };
		m_weights[network][i].Release();
		const HRESULT hr = device->CreateBuffer(&desc, &data, &m_weights[network][i]);
		if (FAILED(hr)) return hr;
	}

	const UINT scale = network >= Upscale ? 2 : 1;
	auto& result = m_results[scale - 1];
	if (result.uav) return S_OK;
	D3D11_TEXTURE2D_DESC desc = CreateTex2DDesc(DXGI_FORMAT_R16G16B16A16_FLOAT, scale * m_width, scale * m_height, Tex2D_DefaultShader);
	desc.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;
	HRESULT hr = device->CreateTexture2D(&desc, nullptr, &result.image.pTexture);
	if (FAILED(hr)) return hr;
	result.image.pTexture->GetDesc(&result.image.desc);
	hr = device->CreateShaderResourceView(result.image.pTexture, nullptr, &result.image.pShaderResource);
	if (FAILED(hr)) return hr;
	return device->CreateUnorderedAccessView(result.image.pTexture, nullptr, &result.uav);
}

// Reads the given number of layers, or only the last one of them in "middle".
void CAnime4K::Dispatch(ID3D11DeviceContext* ctx, int shader, ID3D11Buffer* weights, ID3D11ShaderResourceView* source, UINT layers,
						ID3D11ShaderResourceView* highest, ID3D11UnorderedAccessView* result, ID3D11UnorderedAccessView* highestOut)
{
	// Release the previous outputs first, they are often the next inputs.
	ID3D11UnorderedAccessView* none[2] = {};
	ctx->CSSetUnorderedAccessViews(0, 2, none, nullptr);
	ID3D11ShaderResourceView* srvs[LAYERS + 2] = {};
	if (shader == CS_Middle) {
		srvs[0] = m_layers[layers - 1].srv;
	} else {
		for (UINT i = 0; i < layers; i++) srvs[i] = m_layers[i].srv;
	}
	srvs[LAYERS] = source;
	srvs[LAYERS + 1] = highest;
	ctx->CSSetShaderResources(0, (UINT)std::size(srvs), srvs);
	ID3D11UnorderedAccessView* uavs[2] = { result, highestOut };
	ctx->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
	ID3D11Buffer* buffers[2] = { weights, m_options };
	ctx->CSSetConstantBuffers(0, 2, buffers);
	ctx->CSSetShader(m_shaders[shader], nullptr, 0);
	ctx->Dispatch((m_width + 7) / 8, (m_height + 7) / 8, 1);
}

HRESULT CAnime4K::Run(ID3D11Device* device, ID3D11DeviceContext* ctx, Network network, bool final, const Tex2D_t& picture, Tex2D_t** ppResult)
{
	*ppResult = nullptr;
	if (m_width != picture.desc.Width || m_height != picture.desc.Height) {
		Reset();
		m_width  = picture.desc.Width;
		m_height = picture.desc.Height;
	}
	// After a failure the other result stays valid, because it can still be in use.
	if (m_status == S_FALSE) {
		m_status = Create(device);
		DLogIf(FAILED(m_status), L"CAnime4K::Create() failed with error {}", HR2Str(m_status));
	}
	if (SUCCEEDED(m_status) && !m_weights[network][LAYERS]) {
		m_status = CreateNetwork(device, network);
		DLogIf(FAILED(m_status), L"CAnime4K::CreateNetwork() failed with error {}", HR2Str(m_status));
	}
	if (FAILED(m_status)) return m_status;

	auto& weights = m_weights[network];
	auto& result = m_results[network >= Upscale];
	ID3D11ShaderResourceView* source = picture.pShaderResource;
	const bool carried = network == Upscale;
	const BOOL options[4] = { carried, final };
	ctx->UpdateSubresource(m_options, 0, nullptr, options, 0, 0);

	ctx->OMSetRenderTargets(0, nullptr, nullptr); // the picture was one
	ID3D11SamplerState* samplers[2] = { m_samplers[0], m_samplers[1] };
	ctx->CSSetSamplers(0, 2, samplers);
	if (!carried) {
		Dispatch(ctx, CS_HighestX, nullptr, source, 0, nullptr, nullptr, m_highest[0].uav);
		Dispatch(ctx, CS_HighestY, nullptr, nullptr, 0, m_highest[0].srv, nullptr, m_highest[1].uav);
	}
	Dispatch(ctx, CS_First, weights[0], source, 0, nullptr, m_layers[0].uav, nullptr);
	for (int i = 1; i < LAYERS; i++) {
		Dispatch(ctx, CS_Middle, weights[i], nullptr, i, nullptr, m_layers[i].uav, nullptr);
	}
	Dispatch(ctx, network >= Upscale ? CS_Upscale : CS_Restore, weights[LAYERS], source, LAYERS, m_highest[1].srv, result.uav, nullptr);

	ID3D11UnorderedAccessView* uavs[2] = {};
	ctx->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
	ID3D11ShaderResourceView* srvs[LAYERS + 2] = {};
	ctx->CSSetShaderResources(0, (UINT)std::size(srvs), srvs);
	ID3D11SamplerState* noSamplers[2] = {};
	ctx->CSSetSamplers(0, 2, noSamplers);
	ID3D11Buffer* buffers[2] = {};
	ctx->CSSetConstantBuffers(0, 2, buffers);
	ctx->CSSetShader(nullptr, nullptr, 0);

	*ppResult = &result.image;
	return S_OK;
}
