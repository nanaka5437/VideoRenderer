#include "stdafx.h"
#include "Helper.h"
#include "FrameInterpolator.h"
#include "memc_luma.h"
#include "memc_down.h"
#include "memc_detect.h"
#include "memc_search_first.h"
#include "memc_search.h"
#include "memc_midpoint.h"
#include "memc_synth.h"

namespace {
constexpr UINT Groups(UINT size, UINT group) { return (size + group - 1) / group; }
}

HRESULT CFrameInterpolator::Surface::Create(ID3D11Device* device, DXGI_FORMAT format, UINT width, UINT height)
{
	srv.Release();
	uav.Release();
	w = width;
	h = height;
	D3D11_TEXTURE2D_DESC desc = CreateTex2DDesc(format, width, height, Tex2D_DefaultShader);
	desc.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;
	CComPtr<ID3D11Texture2D> texture;
	HRESULT hr = device->CreateTexture2D(&desc, nullptr, &texture);
	if (FAILED(hr)) return hr;
	hr = device->CreateShaderResourceView(texture, nullptr, &srv);
	if (FAILED(hr)) return hr;
	return device->CreateUnorderedAccessView(texture, nullptr, &uav);
}

void CFrameInterpolator::Reset()
{
	for (auto& shader : m_shaders) shader.Release();
	m_linear.Release();
	for (auto& picture : m_pictures) {
		picture.image.Release();
		for (auto& level : picture.luma) level = {};
	}
	for (auto& level : m_flow) level = {};
	m_motion = {};
	m_cut = {};
	m_resultUAV.Release();
	m_result.Release();
	m_status = S_FALSE;
	m_count = 0;
}

HRESULT CFrameInterpolator::Create(ID3D11Device* device, const D3D11_TEXTURE2D_DESC& desc)
{
	if (device->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0) return E_NOINTERFACE;

	const struct { const BYTE* code; SIZE_T size; } shaders[CS_COUNT] = {
		{ memc_luma,         sizeof(memc_luma) },
		{ memc_down,         sizeof(memc_down) },
		{ memc_detect,       sizeof(memc_detect) },
		{ memc_search_first, sizeof(memc_search_first) },
		{ memc_search,       sizeof(memc_search) },
		{ memc_midpoint,     sizeof(memc_midpoint) },
		{ memc_synth,        sizeof(memc_synth) },
	};
	HRESULT hr = S_OK;
	for (int i = 0; i < CS_COUNT; i++) {
		hr = device->CreateComputeShader(shaders[i].code, shaders[i].size, nullptr, &m_shaders[i]);
		if (FAILED(hr)) return hr;
	}

	D3D11_SAMPLER_DESC sampler{};
	sampler.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
	sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
	sampler.ComparisonFunc = D3D11_COMPARISON_NEVER;
	sampler.MaxLOD = D3D11_FLOAT32_MAX;
	hr = device->CreateSamplerState(&sampler, &m_linear);
	if (FAILED(hr)) return hr;

	for (auto& picture : m_pictures) {
		hr = picture.image.Create(device, desc.Format, desc.Width, desc.Height, Tex2D_DefaultShader);
		if (FAILED(hr)) return hr;
	}
	UINT w = desc.Width, h = desc.Height;
	for (int i = 0; i < LEVELS; i++) {
		for (auto& picture : m_pictures) {
			hr = picture.luma[i].Create(device, DXGI_FORMAT_R8_UNORM, w, h);
			if (FAILED(hr)) return hr;
		}
		hr = m_flow[i].Create(device, DXGI_FORMAT_R16G16B16A16_FLOAT, Groups(w, 8), Groups(h, 8));
		if (FAILED(hr)) return hr;
		w = (w + 1) / 2;
		h = (h + 1) / 2;
	}
	hr = m_motion.Create(device, DXGI_FORMAT_R16G16B16A16_FLOAT, m_flow[0].w, m_flow[0].h);
	if (FAILED(hr)) return hr;
	hr = m_cut.Create(device, DXGI_FORMAT_R8_UNORM, 1, 1);
	if (FAILED(hr)) return hr;

	// Typed UAV writes to B8G8R8A8 are optional in feature level 11_0.
	const DXGI_FORMAT format = desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT ? desc.Format : DXGI_FORMAT_R10G10B10A2_UNORM;
	D3D11_TEXTURE2D_DESC resultDesc = CreateTex2DDesc(format, desc.Width, desc.Height, Tex2D_DefaultShader);
	resultDesc.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;
	hr = device->CreateTexture2D(&resultDesc, nullptr, &m_result.pTexture);
	if (FAILED(hr)) return hr;
	m_result.pTexture->GetDesc(&m_result.desc);
	hr = device->CreateShaderResourceView(m_result.pTexture, nullptr, &m_result.pShaderResource);
	if (FAILED(hr)) return hr;
	return device->CreateUnorderedAccessView(m_result.pTexture, nullptr, &m_resultUAV);
}

void CFrameInterpolator::Run(ID3D11DeviceContext* ctx, int shader, UINT x, UINT y,
							 std::initializer_list<ID3D11ShaderResourceView*> inputs,
							 ID3D11UnorderedAccessView* luma, ID3D11UnorderedAccessView* vectors, ID3D11UnorderedAccessView* image)
{
	// Release the previous outputs first, they are often the next inputs.
	ID3D11UnorderedAccessView* none[3] = {};
	ctx->CSSetUnorderedAccessViews(0, 3, none, nullptr);
	ID3D11ShaderResourceView* srvs[6] = {};
	std::copy(inputs.begin(), inputs.end(), srvs);
	ctx->CSSetShaderResources(0, 6, srvs);
	ID3D11UnorderedAccessView* uavs[3] = { luma, vectors, image };
	ctx->CSSetUnorderedAccessViews(0, 3, uavs, nullptr);
	ctx->CSSetSamplers(0, 1, &m_linear.p);
	ctx->CSSetShader(m_shaders[shader], nullptr, 0);
	ctx->Dispatch(x, y, 1);
}

void CFrameInterpolator::Unbind(ID3D11DeviceContext* ctx)
{
	ID3D11UnorderedAccessView* uavs[3] = {};
	ctx->CSSetUnorderedAccessViews(0, 3, uavs, nullptr);
	ID3D11ShaderResourceView* srvs[6] = {};
	ctx->CSSetShaderResources(0, 6, srvs);
	ID3D11SamplerState* sampler = nullptr;
	ctx->CSSetSamplers(0, 1, &sampler);
	ctx->CSSetShader(nullptr, nullptr, 0);
}

HRESULT CFrameInterpolator::Store(ID3D11Device* device, ID3D11DeviceContext* ctx, const Tex2D_t& picture, REFERENCE_TIME time)
{
	const auto& desc = m_pictures[0].image.desc;
	if (m_status == S_OK && (desc.Width != picture.desc.Width || desc.Height != picture.desc.Height || desc.Format != picture.desc.Format)) {
		Reset();
	}
	if (m_status == S_FALSE) {
		m_status = Create(device, picture.desc);
		DLogIf(FAILED(m_status), L"CFrameInterpolator::Create() failed with error {}", HR2Str(m_status));
	}
	if (FAILED(m_status)) return m_status;

	m_latest ^= 1;
	m_count = std::min(2, m_count + 1);
	m_time = time;

	auto& current = m_pictures[m_latest];
	ctx->CopyResource(current.image.pTexture, picture.pTexture);
	auto& luma = current.luma;
	Run(ctx, CS_Luma, Groups(luma[0].w, 16), Groups(luma[0].h, 16),
		{ nullptr, nullptr, nullptr, nullptr, current.image.pShaderResource }, luma[0].uav, nullptr, nullptr);
	for (int i = 1; i < LEVELS; i++) {
		Run(ctx, CS_Down, Groups(luma[i].w, 16), Groups(luma[i].h, 16), { luma[i - 1].srv }, luma[i].uav, nullptr, nullptr);
	}
	Unbind(ctx);
	return S_OK;
}

HRESULT CFrameInterpolator::Interpolate(ID3D11DeviceContext* ctx, Tex2D_t** ppResult)
{
	*ppResult = nullptr;
	if (FAILED(m_status)) return m_status;
	if (m_count < 2) return E_UNEXPECTED;

	const auto& a = m_pictures[m_latest ^ 1];
	const auto& b = m_pictures[m_latest];
	const int last = LEVELS - 1;
	Run(ctx, CS_Detect, 1, 1, { a.luma[last].srv, b.luma[last].srv }, m_cut.uav, nullptr, nullptr);
	for (int i = last; i >= 0; i--) {
		Run(ctx, i == last ? CS_SearchFirst : CS_Search, m_flow[i].w, m_flow[i].h,
			{ a.luma[i].srv, b.luma[i].srv, i == last ? nullptr : m_flow[i + 1].srv.p }, nullptr, m_flow[i].uav, nullptr);
	}
	Run(ctx, CS_Midpoint, m_motion.w, m_motion.h, { a.luma[0].srv, b.luma[0].srv, m_flow[0].srv }, nullptr, m_motion.uav, nullptr);
	Run(ctx, CS_Synth, Groups(m_result.desc.Width, 16), Groups(m_result.desc.Height, 16),
		{ nullptr, nullptr, m_motion.srv, m_cut.srv, a.image.pShaderResource, b.image.pShaderResource }, nullptr, nullptr, m_resultUAV);
	Unbind(ctx);

	*ppResult = &m_result;
	return S_OK;
}
