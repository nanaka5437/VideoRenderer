#include "stdafx.h"
#include "Helper.h"
#include "Times.h"
#include "FieldMatcher.h"
#include "film_comb.h"
#include "film_weave.h"

namespace {
// The thresholds were chosen with 1080i recordings, see Tests/D3D11FrameInterpolation/README.md.
constexpr int  MIN_SUPPORT = 4;      // pictures
constexpr int  MIN_CLEAN   = 10;     // field pairs, also the distance of tolerated failures
constexpr UINT MIN_MOTION  = 4;      // blocks
constexpr UINT MAX_COMBED  = 8;      // blocks, or this part of what the last picture change caused:
constexpr UINT MAX_COMBED_PART = 10;
constexpr UINT MAX_STRONG  = 4;      // blocks
constexpr int  MIN_MARKS   = 10;     // frames. Encoders also mark single frames of film with 3 + 2 fields, if their fields match.
constexpr REFERENCE_TIME FIELD_DURATIONS[2] = { UNITS * 1001 / 60000, UNITS / 50 };
constexpr REFERENCE_TIME MAX_JITTER = UNITS / 800; // some files have time stamps of 1 ms. 24 pictures per second are near 2 fields of 1/50 s.
}

// CFilmCadence

void CFilmCadence::Reset()
{
	*this = {};
}

// "position" is the one of the earlier field of a frame in its pattern. A picture is taken from one frame if possible. The third
// field of a picture adds nothing.
const CFilmCadence::Step_t& CFilmCadence::StepOf(int pattern, int position)
{
	static const Step_t film[5]  = { { Inside, 1.0f }, { Inside, 0.0f }, { None, 0.0f }, { Inside, 0.5f }, { Across, -0.5f } };
	static const Step_t video[2] = { { Inside, 0.0f }, { Across, -1.0f } };
	return pattern < 5 ? film[position] : video[position];
}

// Adds the pair of "field" and the one before. Returns whether it agrees with the current pattern.
bool CFilmCadence::AddPair(const Pair& pair, int field)
{
	bool contradiction[PATTERNS] = {};
	for (int i = 0; i < PATTERNS; i++) {
		auto& e = m_evidence[i];
		const int position = Position(i, field);
		e.clean = std::min(e.clean + 1, MIN_CLEAN);
		if (position == 0 || (i < 5 && position == 3)) { // a new picture begins
			if (pair.combed >= MIN_MOTION) {
				e.support++;
			}
			e.last[0] = e.last[1];
			e.last[1] = pair.combed;
		}
		else if (pair.strong >= MAX_STRONG
				|| (pair.combed >= MAX_COMBED && pair.combed * MAX_COMBED_PART >= std::max(e.last[0], e.last[1]))) {
			contradiction[i] = true;
			e.support = 0;
			e.clean   = 0;
		}
	}

	bool clean = true;
	m_sinceBad = std::min(m_sinceBad + 1, MIN_CLEAN);
	if (m_pattern >= 0 && contradiction[m_pattern]) {
		clean = false;
		if (m_sinceBad < MIN_CLEAN) {
			m_pattern = -1;
		}
		m_sinceBad = 0;
	}
	if (m_pattern < 0) {
		int best = 0;
		for (int i = 0; i < PATTERNS; i++) {
			const auto& e = m_evidence[i];
			if (e.support >= MIN_SUPPORT && e.clean >= MIN_CLEAN && e.support > best) {
				best = e.support;
				m_pattern = i;
				m_sinceBad = MIN_CLEAN;
			}
		}
	}
	return clean;
}

void CFilmCadence::Advance(int fields)
{
	m_field = (m_field + fields) % 10;
	m_clean[0] = m_clean[1] = true;
}

void CFilmCadence::Judge(int field, const Pair& across, const Pair& inside)
{
	const bool clean[2] = { AddPair(across, field), AddPair(inside, field + 1) };
	if (field == m_field) {
		m_clean[0] = clean[0];
		m_clean[1] = clean[1];
	}
}

void CFilmCadence::Follow(int position)
{
	const int pattern = (m_field + 10 - position) % 5;
	auto& e = m_evidence[pattern];
	e.support = std::max(e.support, MIN_SUPPORT);
	e.clean   = MIN_CLEAN;
	if (m_pattern != pattern) {
		m_pattern  = pattern;
		m_sinceBad = MIN_CLEAN;
	}
}

CFilmCadence::Upcoming CFilmCadence::Next(int fields) const
{
	if (Step(Position(fields)).weave != None) {
		return { 1, fields + Step(Position(fields)).start };
	}
	return { 2, fields + 2 + Step(Position(fields + 2)).start }; // there is never more than one frame without a picture
}

// CPulldownTimes

void CPulldownTimes::Reset()
{
	m_hasTime = false;
	m_time    = 0;
	m_field   = 0;
	m_last[0] = m_last[1] = m_last[2] = 0;
}

void CPulldownTimes::Add(REFERENCE_TIME time)
{
	if (!m_hasTime) {
		m_time    = time;
		m_hasTime = true;
		return;
	}
	if (time == m_time) return;
	const REFERENCE_TIME interval = time - m_time;
	m_time = time;
	m_last[2] = m_last[1];
	m_last[1] = m_last[0];
	m_last[0] = 0;
	for (const REFERENCE_TIME field : FIELD_DURATIONS) {
		for (const int fields : { 2, 3 }) {
			if (std::abs(interval - fields * field) < MAX_JITTER) {
				m_last[0] = fields;
				m_field   = field;
			}
		}
	}
}

// CFieldMatcher

void CFieldMatcher::Release()
{
	for (auto& shader : m_shaders) shader.Release();
	m_constants.Release();
	m_counts.Release();
	m_countsUAV.Release();
	for (auto& result : m_results) result.Release();
	for (auto& frame : m_frames) frame = {};
	for (auto& combs : m_combs) combs = {};
	m_picture.Release();
	m_pictureLuma.Release();
	m_pictureChroma.Release();
}

void CFieldMatcher::Reset()
{
	Release();
	Forget();
	m_marks = 0;
	m_desc = {};
	m_status = S_FALSE;
}

void CFieldMatcher::Forget()
{
	m_count = 0;
	m_pending = 0;
	m_whole = false;
	m_cadence.Reset();
}

HRESULT CFieldMatcher::Create(ID3D11Device* device)
{
	if (device->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0) return E_NOINTERFACE;
	const bool b8bit = m_desc.Format == DXGI_FORMAT_NV12;
	if ((!b8bit && m_desc.Format != DXGI_FORMAT_P010 && m_desc.Format != DXGI_FORMAT_P016) || m_desc.Width < 16 || m_desc.Height < 16) {
		return E_INVALIDARG;
	}
	const DXGI_FORMAT lumaFormat   = b8bit ? DXGI_FORMAT_R8_UNORM   : DXGI_FORMAT_R16_UNORM;
	const DXGI_FORMAT chromaFormat = b8bit ? DXGI_FORMAT_R8G8_UNORM : DXGI_FORMAT_R16G16_UNORM;

	HRESULT hr = device->CreateComputeShader(film_comb, sizeof(film_comb), nullptr, &m_shaders[CS_Comb]);
	if (FAILED(hr)) return hr;
	hr = device->CreateComputeShader(film_weave, sizeof(film_weave), nullptr, &m_shaders[CS_Weave]);
	if (FAILED(hr)) return hr;

	D3D11_BUFFER_DESC buffer = { 16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER };
	hr = device->CreateBuffer(&buffer, nullptr, &m_constants);
	if (FAILED(hr)) return hr;
	buffer = { 16, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0, D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS };
	hr = device->CreateBuffer(&buffer, nullptr, &m_counts);
	if (FAILED(hr)) return hr;
	D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc = { DXGI_FORMAT_R32_TYPELESS, D3D11_UAV_DIMENSION_BUFFER };
	uavDesc.Buffer = { 0, 4, D3D11_BUFFER_UAV_FLAG_RAW };
	hr = device->CreateUnorderedAccessView(m_counts, &uavDesc, &m_countsUAV);
	if (FAILED(hr)) return hr;
	buffer = { 16, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ };
	for (auto& result : m_results) {
		hr = device->CreateBuffer(&buffer, nullptr, &result);
		if (FAILED(hr)) return hr;
	}

	for (auto& frame : m_frames) {
		const D3D11_TEXTURE2D_DESC desc = CreateTex2DDesc(m_desc.Format, m_desc.Width, m_desc.Height, Tex2D_DefaultShader);
		hr = device->CreateTexture2D(&desc, nullptr, &frame.texture);
		if (FAILED(hr)) return hr;
		CD3D11_SHADER_RESOURCE_VIEW_DESC srvDesc(D3D11_SRV_DIMENSION_TEXTURE2D, lumaFormat, 0, 1);
		hr = device->CreateShaderResourceView(frame.texture, &srvDesc, &frame.luma);
		if (FAILED(hr)) return hr;
		srvDesc.Format = chromaFormat;
		hr = device->CreateShaderResourceView(frame.texture, &srvDesc, &frame.chroma);
		if (FAILED(hr)) return hr;
	}

	for (auto& combs : m_combs) {
		D3D11_TEXTURE2D_DESC desc = CreateTex2DDesc(DXGI_FORMAT_R16G16_FLOAT, m_desc.Width / 16, m_desc.Height / 16, Tex2D_DefaultShader);
		desc.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;
		CComPtr<ID3D11Texture2D> texture;
		hr = device->CreateTexture2D(&desc, nullptr, &texture);
		if (FAILED(hr)) return hr;
		hr = device->CreateShaderResourceView(texture, nullptr, &combs.srv);
		if (FAILED(hr)) return hr;
		hr = device->CreateUnorderedAccessView(texture, nullptr, &combs.uav);
		if (FAILED(hr)) return hr;
	}

	D3D11_TEXTURE2D_DESC desc = CreateTex2DDesc(m_desc.Format, m_desc.Width, m_desc.Height, Tex2D_Default);
	desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_RENDER_TARGET; // one of them is needed for the input of a video processor
	hr = device->CreateTexture2D(&desc, nullptr, &m_picture);
	if (FAILED(hr)) return hr;
	CD3D11_UNORDERED_ACCESS_VIEW_DESC planeDesc(D3D11_UAV_DIMENSION_TEXTURE2D, lumaFormat);
	hr = device->CreateUnorderedAccessView(m_picture, &planeDesc, &m_pictureLuma);
	if (FAILED(hr)) return hr;
	planeDesc.Format = chromaFormat;
	return device->CreateUnorderedAccessView(m_picture, &planeDesc, &m_pictureChroma);
}

void CFieldMatcher::Dispatch(ID3D11DeviceContext* ctx, int shader, bool across, UINT x, UINT y)
{
	const UINT constants[4] = { m_bottomFirst, across };
	ctx->UpdateSubresource(m_constants, 0, nullptr, constants, 0, 0);

	const auto& now    = m_frames[m_number % 2];
	const auto& before = m_frames[(m_number + 1) % 2];
	ID3D11ShaderResourceView* srvs[6] = { now.luma, before.luma, now.chroma, before.chroma };
	ID3D11UnorderedAccessView* uavs[4] = {};
	if (shader == CS_Comb) {
		srvs[4] = m_combs[(m_number + 2) % 3].srv;
		srvs[5] = m_combs[(m_number + 1) % 3].srv;
		uavs[0] = m_combs[m_number % 3].uav;
		uavs[1] = m_countsUAV;
	} else {
		uavs[2] = m_pictureLuma;
		uavs[3] = m_pictureChroma;
	}
	ctx->CSSetShaderResources(0, 6, srvs);
	ctx->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
	ctx->CSSetConstantBuffers(0, 1, &m_constants.p);
	ctx->CSSetShader(m_shaders[shader], nullptr, 0);
	ctx->Dispatch(x, y, 1);

	std::fill(std::begin(srvs), std::end(srvs), nullptr);
	std::fill(std::begin(uavs), std::end(uavs), nullptr);
	ID3D11Buffer* constantBuffer = nullptr;
	ctx->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
	ctx->CSSetShaderResources(0, 6, srvs);
	ctx->CSSetConstantBuffers(0, 1, &constantBuffer);
	ctx->CSSetShader(nullptr, nullptr, 0);
}

void CFieldMatcher::Measure(ID3D11DeviceContext* ctx)
{
	const UINT zero[4] = {};
	ctx->ClearUnorderedAccessViewUint(m_countsUAV, zero);
	Dispatch(ctx, CS_Comb, false, m_desc.Width / 16, m_desc.Height / 16);
	m_result = (m_result + 1) % RESULTS;
	ctx->CopyResource(m_results[m_result], m_counts);
	m_fields[m_result] = m_cadence.Field();
	m_pending++;
}

// Reads the oldest result. Returns DXGI_ERROR_WAS_STILL_DRAWING if it is not there yet.
HRESULT CFieldMatcher::Judge(ID3D11DeviceContext* ctx, bool wait)
{
	const UINT oldest = (m_result + 1 + RESULTS - m_pending) % RESULTS;
	D3D11_MAPPED_SUBRESOURCE mapped;
	const HRESULT hr = ctx->Map(m_results[oldest], 0, D3D11_MAP_READ, wait ? 0 : D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
	if (FAILED(hr)) return hr;
	const UINT* counts = static_cast<const UINT*>(mapped.pData);
	m_cadence.Judge(m_fields[oldest], { counts[0], counts[1] }, { counts[2], counts[3] });
	ctx->Unmap(m_results[oldest], 0);
	m_pending--;
	return S_OK;
}

HRESULT CFieldMatcher::Wait(ID3D11DeviceContext* ctx, uint64_t tick)
{
	const uint64_t tickPoll = GetPreciseTick() + GetPreciseTicksPerSecondI() / 1000;
	bool flushed = false;
	while (m_pending) {
		const HRESULT hr = Judge(ctx, false);
		if (hr == DXGI_ERROR_WAS_STILL_DRAWING) {
			const uint64_t tickNow = GetPreciseTick();
			if (tickNow >= tick) return S_FALSE;
			if (!flushed) {
				ctx->Flush();
				flushed = true;
			}
			Sleep(tickNow < tickPoll ? 0 : 1); // it takes less than 1 ms on fast adapters
		}
		else if (FAILED(hr)) {
			Forget();
			return hr;
		}
	}
	return S_OK;
}

HRESULT CFieldMatcher::Add(ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11Texture2D* source, UINT slice, UINT width, UINT height,
						   D3D11_VIDEO_FRAME_FORMAT format, REFERENCE_TIME time, REFERENCE_TIME duration, const CPulldownTimes& times)
{
	const bool marked = format == D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
	const bool expected = m_bottomFirst != (times.Fields() == 3); // a frame with 3 fields begins and ends with the same one
	const bool bottomFirst = marked ? expected : format == D3D11_VIDEO_FRAME_FORMAT_INTERLACED_BOTTOM_FIELD_FIRST;

	D3D11_TEXTURE2D_DESC desc;
	source->GetDesc(&desc);
	if (width != m_desc.Width || height != m_desc.Height || desc.Format != m_desc.Format) {
		Reset();
		m_desc = { width, height, 1, 1, desc.Format };
		m_status = Create(device);
		if (FAILED(m_status)) {
			DLog(L"CFieldMatcher::Create() failed with error {}", HR2Str(m_status));
			Release();
		}
	}
	if (FAILED(m_status)) return m_status;

	if (m_count) {
		const REFERENCE_TIME interval = time - m_time;
		if (interval == 0) return S_FALSE;
		const bool gap = !times.Fields() && (interval < duration / 2 || interval > duration * 3 / 2);
		if (gap || (bottomFirst != expected && !m_marks)) {
			Forget();
		}
	}
	while (m_pending) {
		const HRESULT hr = Judge(ctx, m_pending == RESULTS);
		if (hr == DXGI_ERROR_WAS_STILL_DRAWING) break;
		if (FAILED(hr)) Forget();
	}
	m_marks = marked ? std::min(m_marks + 1, MIN_MARKS) : 0;
	m_number = (m_number + 1) % 6;
	m_count = std::min(m_count + 1, 2u);
	m_time = time;
	m_bottomFirst = bottomFirst;

	// Whole pictures that are shown for 3 and 2 fields are at the same places of the pattern as those in interlaced frames.
	const bool pulldown = marked && times.Found();
	m_cadence.Advance(times.Fields() ? times.Fields() : 2);
	if (pulldown) m_cadence.Follow(times.Position());
	m_whole = pulldown || (m_marks == MIN_MARKS && m_cadence.WholeFrames());

	const D3D11_BOX box = { 0, 0, 0, width, height, 1 };
	ctx->CopySubresourceRegion(m_frames[m_number % 2].texture, 0, 0, 0, 0, source, slice, &box);
	if (m_count == 1) {
		// there is nothing to compare with yet
		const float none[4] = {};
		for (auto& combs : m_combs) ctx->ClearUnorderedAccessViewFloat(combs.uav, none);
		return S_OK;
	}
	Measure(ctx);
	return S_OK;
}

HRESULT CFieldMatcher::Weave(ID3D11DeviceContext* ctx)
{
	if (FAILED(m_status)) return m_status;
	const auto weave = m_cadence.Picture();
	if (m_count < 2 || weave == CFilmCadence::None) return E_UNEXPECTED;
	Dispatch(ctx, CS_Weave, weave == CFilmCadence::Across, (m_desc.Width / 2 + 7) / 8, (m_desc.Height / 2 + 7) / 8);
	return S_OK;
}
