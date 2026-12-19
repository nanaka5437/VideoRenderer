#include "stdafx.h"
#include "Helper.h"
#include "FrameInterpolator.h"
#include "memc_luma.h"
#include "memc_down.h"
#include "memc_detect.h"
#include "memc_search_first.h"
#include "memc_search.h"
#include "memc_motion.h"
#include "memc_compare.h"
#include "memc_doubt.h"
#include "memc_synth.h"

namespace {
constexpr UINT Groups(UINT size, UINT group) { return (size + group - 1) / group; }

// Maps PQ codes to the range of SDR pictures. SDR white is at 366 nits like in the output of RTX Video HDR.
constexpr float PQ_SCALE = 2.4f;
// 1.0 in the luma textures, enough for 10000 nits.
constexpr float PQ_LUMA_STEPS = 600;

// CSearchEffort decides after this number of source pictures, about 4 seconds.
constexpr int EFFORT_PICTURES = 96;
constexpr int EFFORT_LOST     = 2;
// Parts of the time between two pictures. The lighter search takes about two thirds of the time.
constexpr double EFFORT_SLOW  = 1 / 3.0;
constexpr double EFFORT_FAST  = 1 / 6.0;
}

void CSearchEffort::Add(double load)
{
	m_load += std::min(load, 2.0); // a single delay is no reason
	m_timed++;
	Count();
}

void CSearchEffort::Count()
{
	if (++m_pictures < EFFORT_PICTURES) return;
	if (m_timed) {
		const double load = m_load / m_timed;
		m_light = m_light ? load > EFFORT_FAST : load > EFFORT_SLOW && m_lost >= EFFORT_LOST;
	}
	m_load = 0;
	m_timed = m_pictures = m_lost = 0;
}

bool CInterpolationSchedule::SetRates(double refreshRate, double frameRate)
{
	if (refreshRate <= 0 || frameRate <= 0) return false;

	// Fast displays get an integer part of their rate, which is as even and takes less time.
	const double enough = 0.98 * std::max(60.0, 2 * frameRate);
	const double ratio = refreshRate / std::max(1.0, std::floor(refreshRate / enough)) / frameRate;

	// The simplest fraction shows the most source pictures unchanged. The tolerance covers the factor 1000/1001.
	int num, den = 0;
	do {
		den++;
		num = (int)std::round(ratio * den);
	} while (den < 40 && std::abs(num / (ratio * den) - 1) > 0.0015);

	if (num <= 0) {
		m_num = m_den = 1;
		Restart();
		return false;
	}

	// The frame rate is measured. Keep the fraction while it varies a little, unless a simpler one fits.
	if (den < m_den || std::abs(m_num / (ratio * m_den) - 1) > 0.005) {
		m_num = num;
		m_den = den;
		Restart();
	}
	return m_num > 1.1 * m_den;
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
	m_constants.Release();
	for (auto& picture : m_pictures) {
		picture.image.Release();
		for (auto& level : picture.luma) level = {};
	}
	for (auto& level : m_flow) level = {};
	m_motion = {};
	m_difference = {};
	m_doubt = {};
	m_cut = {};
	m_resultUAV.Release();
	m_result.Release();
	for (auto& timer : m_timers) timer = {};
	m_status = S_FALSE;
	m_width = m_height = 0;
	m_format = DXGI_FORMAT_UNKNOWN;
	m_pq = false;
	m_count = 0;
	m_searched = false;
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
		{ memc_motion,       sizeof(memc_motion) },
		{ memc_compare,      sizeof(memc_compare) },
		{ memc_doubt,        sizeof(memc_doubt) },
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
	const D3D11_BUFFER_DESC constants = { 16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER };
	hr = device->CreateBuffer(&constants, nullptr, &m_constants);
	if (FAILED(hr)) return hr;
	for (auto& timer : m_timers) {
		const D3D11_QUERY_DESC disjoint = { D3D11_QUERY_TIMESTAMP_DISJOINT }, timestamp = { D3D11_QUERY_TIMESTAMP };
		hr = device->CreateQuery(&disjoint, &timer.disjoint);
		if (FAILED(hr)) return hr;
		hr = device->CreateQuery(&timestamp, &timer.begin);
		if (FAILED(hr)) return hr;
		hr = device->CreateQuery(&timestamp, &timer.end);
		if (FAILED(hr)) return hr;
	}

	for (auto& picture : m_pictures) {
		hr = picture.image.Create(device, desc.Format, desc.Width, desc.Height, Tex2D_DefaultShader);
		if (FAILED(hr)) return hr;
	}
	UINT w = desc.Width, h = desc.Height;
	for (int i = 0; i < LEVELS; i++) {
		for (auto& picture : m_pictures) {
			hr = picture.luma[i].Create(device, m_pq ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8_UNORM, w, h);
			if (FAILED(hr)) return hr;
		}
		hr = m_flow[i].Create(device, DXGI_FORMAT_R16G16B16A16_FLOAT, Groups(w, 8), Groups(h, 8));
		if (FAILED(hr)) return hr;
		w = (w + 1) / 2;
		h = (h + 1) / 2;
	}
	hr = m_motion.Create(device, DXGI_FORMAT_R16G16B16A16_FLOAT, m_flow[0].w, m_flow[0].h);
	if (FAILED(hr)) return hr;
	hr = m_difference.Create(device, DXGI_FORMAT_R16G16B16A16_FLOAT, m_flow[0].w, m_flow[0].h);
	if (FAILED(hr)) return hr;
	hr = m_doubt.Create(device, DXGI_FORMAT_R8_UNORM, m_flow[0].w, m_flow[0].h);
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
	ctx->CSSetConstantBuffers(0, 1, &m_constants.p);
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
	ID3D11Buffer* constants = nullptr;
	ctx->CSSetConstantBuffers(0, 1, &constants);
	ctx->CSSetShader(nullptr, nullptr, 0);
}

void CFrameInterpolator::SetConstants(ID3D11DeviceContext* ctx, float position)
{
	const float constants[4] = { position, m_pq ? PQ_SCALE : 0, m_pq ? PQ_LUMA_STEPS : 255, m_finest ? 2.f : 1.f };
	ctx->UpdateSubresource(m_constants, 0, nullptr, constants, 0, 0);
}

HRESULT CFrameInterpolator::Store(ID3D11Device* device, ID3D11DeviceContext* ctx, const Tex2D_t& picture, REFERENCE_TIME time, bool pq)
{
	if (m_status != S_FALSE && (m_width != picture.desc.Width || m_height != picture.desc.Height || m_format != picture.desc.Format || m_pq != pq)) {
		Reset();
	}
	if (m_status == S_FALSE) {
		m_pq = pq;
		const HRESULT hr = Create(device, picture.desc);
		if (FAILED(hr)) {
			Reset();
		}
		m_width  = picture.desc.Width;
		m_height = picture.desc.Height;
		m_format = picture.desc.Format;
		m_pq     = pq;
		m_status = hr;
		DLogIf(FAILED(m_status), L"CFrameInterpolator::Create() failed with error {}", HR2Str(m_status));
	}
	if (FAILED(m_status)) return m_status;

	m_latest ^= 1;
	m_count = std::min(2, m_count + 1);
	m_time = time;
	m_searched = false;

	auto& current = m_pictures[m_latest];
	ctx->CopyResource(current.image.pTexture, picture.pTexture);
	auto& luma = current.luma;
	SetConstants(ctx, 0);
	Run(ctx, CS_Luma, Groups(luma[0].w, 16), Groups(luma[0].h, 16),
		{ nullptr, nullptr, nullptr, nullptr, current.image.pShaderResource }, luma[0].uav, nullptr, nullptr);
	for (int i = 1; i < LEVELS; i++) {
		Run(ctx, CS_Down, Groups(luma[i].w, 16), Groups(luma[i].h, 16), { luma[i - 1].srv }, luma[i].uav, nullptr, nullptr);
	}
	Unbind(ctx);
	return S_OK;
}

bool CFrameInterpolator::ReadTime(ID3D11DeviceContext* ctx, double& time)
{
	for (auto& timer : m_timers) {
		D3D11_QUERY_DATA_TIMESTAMP_DISJOINT info;
		UINT64 begin, end;
		if (timer.pending
				&& ctx->GetData(timer.disjoint, &info, sizeof(info), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK
				&& ctx->GetData(timer.begin, &begin, sizeof(begin), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK
				&& ctx->GetData(timer.end, &end, sizeof(end), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK) {
			timer.pending = false;
			if (!info.Disjoint && info.Frequency && end > begin) {
				time = (end - begin) * 1000.0 / info.Frequency;
				return true;
			}
		}
	}
	return false;
}

HRESULT CFrameInterpolator::Interpolate(ID3D11DeviceContext* ctx, float position, Tex2D_t** ppResult)
{
	*ppResult = nullptr;
	if (FAILED(m_status)) return m_status;
	if (m_count < 2) return E_UNEXPECTED;

	const auto& a = m_pictures[m_latest ^ 1];
	const auto& b = m_pictures[m_latest];
	Timer* timer = nullptr;
	if (!m_searched) {
		m_finest = m_light ? 1 : 0;
		timer = std::find_if(std::begin(m_timers), std::end(m_timers), [](const Timer& t) { return !t.pending; });
		if (timer == std::end(m_timers)) {
			timer = nullptr;
		} else {
			ctx->Begin(timer->disjoint);
			ctx->End(timer->begin);
		}
	}
	SetConstants(ctx, position);
	if (!m_searched) {
		const int last = LEVELS - 1;
		Run(ctx, CS_Detect, 1, 1, { a.luma[last].srv, b.luma[last].srv }, m_cut.uav, nullptr, nullptr);
		for (int i = last; i >= m_finest; i--) {
			Run(ctx, i == last ? CS_SearchFirst : CS_Search, Groups(m_flow[i].w, 2), m_flow[i].h,
				{ a.luma[i].srv, b.luma[i].srv, i == last ? nullptr : m_flow[i + 1].srv.p }, nullptr, m_flow[i].uav, nullptr);
		}
		m_searched = true;
	}
	Run(ctx, CS_Motion, Groups(m_motion.w, 4), m_motion.h, { a.luma[0].srv, b.luma[0].srv, m_flow[m_finest].srv }, nullptr, m_motion.uav, nullptr);
	Run(ctx, CS_Compare, Groups(m_motion.w, 8), Groups(m_motion.h, 8),
		{ a.luma[0].srv, b.luma[0].srv, m_motion.srv }, nullptr, m_difference.uav, nullptr);
	Run(ctx, CS_Doubt, Groups(m_doubt.w, 8), Groups(m_doubt.h, 8), { nullptr, nullptr, m_difference.srv }, m_doubt.uav, nullptr, nullptr);
	Run(ctx, CS_Synth, Groups(m_result.desc.Width, 16), Groups(m_result.desc.Height, 16),
		{ m_doubt.srv, nullptr, m_motion.srv, m_cut.srv, a.image.pShaderResource, b.image.pShaderResource }, nullptr, nullptr, m_resultUAV);
	Unbind(ctx);
	if (timer) {
		ctx->End(timer->end);
		ctx->End(timer->disjoint);
		timer->pending = true;
	}

	*ppResult = &m_result;
	return S_OK;
}
