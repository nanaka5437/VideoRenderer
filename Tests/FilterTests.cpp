/*
 * Black-box tests against the built renderer (MpcVideoRenderer(64).ax) (fork addition).
 *
 * The upstream decoder builds its allocator from the renderer's GetAllocatorRequirements()
 * (CBaseOutputPin::DecideAllocator), and some decoders only override part of it. These tests
 * replay those patterns with a standard DirectShow memory allocator and require Commit() to
 * succeed: with cbBuffer = 0 in the requirements, MPC Video Decoder's hardware path failed
 * with VFW_E_SIZENOTSET and the graph could not run (regression from #43, fixed by #50).
 */

#include "stdafx.h"
#include "TestFramework.h"
#include "TestEnv.h"
#include "DisplayConfig.h"
#include <SubRenderIntf.h>
#include "FilterInterfaces.h"

namespace {

// {71F080AA-8661-4093-B15E-4F6903E77D0A}
const CLSID CLSID_MpcVideoRenderer = { 0x71f080aa, 0x8661, 0x4093, { 0xb1, 0x5e, 0x4f, 0x69, 0x03, 0xe7, 0x7d, 0x0a } };

struct ComInit {
	HRESULT hr;
	ComInit() : hr(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)) {}
	~ComInit() { if (SUCCEEDED(hr)) CoUninitialize(); }
};

std::string Hr(HRESULT hr)
{
	char buf[16];
	sprintf_s(buf, "0x%08lX", (unsigned long)hr);
	return buf;
}

// Loads the renderer module once and creates a filter instance from it.
HRESULT CreateRenderer(IBaseFilter** ppFilter)
{
	static HMODULE module = LoadLibraryW(testenv::FilterPath().c_str());
	if (!module) {
		return HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND);
	}
	using DllGetClassObjectFn = HRESULT(STDAPICALLTYPE*)(REFCLSID, REFIID, LPVOID*);
	auto getClassObject = (DllGetClassObjectFn)GetProcAddress(module, "DllGetClassObject");
	if (!getClassObject) {
		return E_NOINTERFACE;
	}
	CComPtr<IClassFactory> factory;
	HRESULT hr = getClassObject(CLSID_MpcVideoRenderer, IID_PPV_ARGS(&factory));
	if (FAILED(hr)) {
		return hr;
	}
	return factory->CreateInstance(nullptr, IID_PPV_ARGS(ppFilter));
}

HRESULT GetInputPin(IBaseFilter* pFilter, IPin** ppPin)
{
	CComPtr<IEnumPins> pins;
	HRESULT hr = pFilter->EnumPins(&pins);
	if (FAILED(hr)) {
		return hr;
	}
	for (CComPtr<IPin> pin; pins->Next(1, &pin, nullptr) == S_OK; pin.Release()) {
		PIN_DIRECTION dir;
		if (SUCCEEDED(pin->QueryDirection(&dir)) && dir == PINDIR_INPUT) {
			*ppPin = pin.Detach();
			return S_OK;
		}
	}
	return E_FAIL;
}

// Gets the renderer's allocator requirements the way CBaseOutputPin::DecideAllocator does.
bool GetRequirements(ALLOCATOR_PROPERTIES& props)
{
	CComPtr<IBaseFilter> filter;
	const HRESULT hr = CreateRenderer(&filter);
	CHECK_MSG(SUCCEEDED(hr), "creating the renderer from " + std::string(testenv::FilterPath().begin(), testenv::FilterPath().end())
		+ " failed: " + Hr(hr));
	if (FAILED(hr)) {
		return false;
	}
	CComPtr<IPin> pin;
	REQUIRE(SUCCEEDED(GetInputPin(filter, &pin)));
	CComQIPtr<IMemInputPin> memPin(pin);
	REQUIRE(memPin);

	ZeroMemory(&props, sizeof(props));
	memPin->GetAllocatorRequirements(&props);
	if (props.cbAlign == 0) {
		props.cbAlign = 1;
	}
	return true;
}

// SetProperties + Commit + one GetBuffer on a standard memory allocator.
void CheckAllocatorCommits(const char* pattern, const ALLOCATOR_PROPERTIES& request)
{
	CComPtr<IMemAllocator> alloc;
	REQUIRE(SUCCEEDED(alloc.CoCreateInstance(CLSID_MemoryAllocator)));

	ALLOCATOR_PROPERTIES req = request;
	ALLOCATOR_PROPERTIES actual = {};
	HRESULT hr = alloc->SetProperties(&req, &actual);
	CHECK_MSG(SUCCEEDED(hr), std::string(pattern) + ": SetProperties failed: " + Hr(hr));
	if (FAILED(hr)) {
		return;
	}
	CHECK_MSG(actual.cBuffers >= req.cBuffers && actual.cbBuffer >= req.cbBuffer,
		std::string(pattern) + ": allocator returned fewer/smaller buffers than requested");

	hr = alloc->Commit();
	CHECK_MSG(SUCCEEDED(hr), std::string(pattern) + ": Commit failed: " + Hr(hr)
		+ " (cBuffers=" + std::to_string(req.cBuffers) + ", cbBuffer=" + std::to_string(req.cbBuffer) + ")");
	if (FAILED(hr)) {
		return;
	}
	{
		CComPtr<IMediaSample> sample;
		hr = alloc->GetBuffer(&sample, nullptr, nullptr, 0);
		CHECK_MSG(SUCCEEDED(hr), std::string(pattern) + ": GetBuffer failed: " + Hr(hr));
	}
	alloc->Decommit();
}

} // namespace

TEST(Filter_SubtitleTiming)
{
	ComInit com;
	CComPtr<IBaseFilter> filter;
	REQUIRE(SUCCEEDED(CreateRenderer(&filter)));
	CComQIPtr<ISubRenderOptions> options(filter);
	REQUIRE(options);
	ULONGLONG duration = 0;
	REQUIRE(options->GetUlonglong("frameRate", &duration) == S_OK);
	CHECK_EQ(duration, 400000ULL);

	double hz = -1;
	REQUIRE(options->GetDouble("refreshRate", &hz) == S_OK);
	std::vector<DisplayConfig_t> displays;
	GetDisplayConfigs(displays);
	bool found = false;
	for (const auto& display : displays) {
		const auto rate = display.refreshRate;
		if (rate.Denominator && hz == double(rate.Numerator) / rate.Denominator) {
			found = true;
		}
	}
	CHECK_MSG(found || (displays.empty() && hz == 0), "Unexpected refresh rate: " + std::to_string(hz));
}

// The setting is saved to the registry of the current user, so the test restores it.
TEST(Filter_FrameInterpolationSwitch)
{
	ComInit com;
	CComPtr<IExFilterConfig> config;
	// only one instance may exist at a time
	const auto recreate = [&config]() {
		config.Release();
		CComPtr<IBaseFilter> filter;
		return SUCCEEDED(CreateRenderer(&filter)) && SUCCEEDED(filter.QueryInterface(&config));
	};
	REQUIRE(recreate());

	bool initial = false;
	REQUIRE(config->Flt_GetBool("frameInterpolation", &initial) == S_OK);
	bool active = true;
	CHECK(config->Flt_GetBool("frameInterpolationActive", &active) == S_OK);
	CHECK(!active); // nothing is played
	CHECK(config->Flt_SetBool("frameInterpolationActive", true) == E_INVALIDARG);
	for (const char* field : { "frameInterpolationSourceRate", "frameInterpolationOutputRate" }) {
		double rate = -1;
		CHECK(config->Flt_GetDouble(field, &rate) == S_OK);
		CHECK_EQ(rate, 0.0);
		CHECK(config->Flt_GetDouble(field, nullptr) == E_POINTER);
	}
	double unknown = 0;
	CHECK(config->Flt_GetDouble("frameInterpolation", &unknown) == E_INVALIDARG);

	for (const bool value : { !initial, initial }) {
		CHECK(config->Flt_SetBool("frameInterpolation", value) == S_OK);
		bool current = !value;
		CHECK(config->Flt_GetBool("frameInterpolation", &current) == S_OK);
		CHECK_EQ(current, value);

		// a new instance reads the saved setting
		REQUIRE(recreate());
		current = !value;
		CHECK(config->Flt_GetBool("frameInterpolation", &current) == S_OK);
		CHECK_EQ(current, value);
	}
}

TEST(Filter_AllocatorRequirementsHaveBufferSize)
{
	ComInit com;
	ALLOCATOR_PROPERTIES props;
	if (!GetRequirements(props)) {
		return;
	}
	CHECK_MSG(props.cbBuffer > 0, "GetAllocatorRequirements returned cbBuffer = " + std::to_string(props.cbBuffer)
		+ "; decoders that only override cBuffers then fail to commit their allocator");
}

TEST(Filter_HardwareDecoderPatternCommits)
{
	// MPC Video Decoder in D3D11/DXVA2 mode (CMPCVideoDecFilter::DecideBufferSize):
	// keeps the requirements and only sets the number of surfaces.
	ComInit com;
	ALLOCATOR_PROPERTIES props;
	if (!GetRequirements(props)) {
		return;
	}
	props.cBuffers = 22;
	CheckAllocatorCommits("hardware decoder pattern", props);
}

TEST(Filter_SoftwareDecoderPatternCommits)
{
	// Software decoders and TVTest Video Decoder (CBaseVideoFilter::DecideBufferSize):
	// overwrite everything with their own values.
	ComInit com;
	ALLOCATOR_PROPERTIES props;
	if (!GetRequirements(props)) {
		return;
	}
	props.cBuffers = 4;
	props.cbBuffer = 1920 * 1080 * 3 / 2;
	props.cbAlign = 1;
	props.cbPrefix = 0;
	CheckAllocatorCommits("software decoder pattern", props);
}

namespace {

// Upstream filter that offers a 64x48 NV12 frame with this rcSource. It is only connected and never runs.
class SourceRectFilter final : public CBaseFilter {
	class Pin final : public CBaseOutputPin {
	public:
		CMediaType type;
		Pin(CBaseFilter* filter, CCritSec* lock, HRESULT* hr) : CBaseOutputPin(L"Pin", filter, lock, hr, L"Out") {}
		HRESULT CheckMediaType(const CMediaType* mt) override { return *mt == type ? S_OK : VFW_E_TYPE_NOT_ACCEPTED; }
		HRESULT DecideBufferSize(IMemAllocator* allocator, ALLOCATOR_PROPERTIES* props) override {
			*props = { 1, (long)type.GetSampleSize(), 1, 0 };
			ALLOCATOR_PROPERTIES actual;
			return allocator->SetProperties(props, &actual);
		}
	};
	CCritSec m_lock;
	HRESULT m_hr = S_OK;
public:
	Pin pin;
	SourceRectFilter(const RECT& rcSource) : CBaseFilter(L"Source", nullptr, &m_lock, GUID_NULL), pin(this, &m_lock, &m_hr) {
		CMediaType& mt = pin.type;
		mt.SetType(&MEDIATYPE_Video);
		mt.SetSubtype(&MEDIASUBTYPE_NV12);
		mt.SetFormatType(&FORMAT_VideoInfo2);
		auto vih2 = (VIDEOINFOHEADER2*)mt.AllocFormatBuffer(sizeof(VIDEOINFOHEADER2));
		*vih2 = {};
		vih2->rcSource = rcSource;
		vih2->bmiHeader = { sizeof(BITMAPINFOHEADER), 64, 48, 1, 12, MAKEFOURCC('N', 'V', '1', '2'), 64 * 48 * 3 / 2 };
		mt.SetSampleSize(vih2->bmiHeader.biSizeImage);
	}
	int GetPinCount() override { return 1; }
	CBasePin* GetPin(int n) override { return n ? nullptr : &pin; }
};

} // namespace

TEST(Filter_SourceRectStaysInsideFrame)
{
	ComInit com;
	CComPtr<IBaseFilter> renderer;
	REQUIRE(SUCCEEDED(CreateRenderer(&renderer)));
	CComPtr<IPin> input;
	REQUIRE(SUCCEEDED(GetInputPin(renderer, &input)));
	CComQIPtr<IBasicVideo> video(renderer);
	REQUIRE(video);

	const struct { const char* name; RECT source, expected; } cases[] = {
		{ "none",       { 0, 0, 0, 0 },        { 0, 0, 64, 48 } },
		{ "cropped",    { 8, 8, 40, 32 },      { 8, 8, 40, 32 } },
		{ "empty",      { 8, 8, 8, 8 },        { 0, 0, 64, 48 } }, // was a division by zero
		{ "reversed",   { 64, 48, 0, 0 },      { 0, 0, 64, 48 } },
		{ "too large",  { 0, 0, 128, 96 },     { 0, 0, 64, 48 } },
		{ "outside",    { 128, 96, 192, 144 }, { 0, 0, 64, 48 } },
	};
	for (const auto& c : cases) {
		auto filter = new SourceRectFilter(c.source);
		CComPtr<IBaseFilter> source(filter);

		HRESULT hr = E_FAIL;
		unsigned long exception = 0;
		const bool returned = tf::RunGuarded([&] { hr = filter->pin.Connect(input, &filter->pin.type); }, &exception);
		CHECK_MSG(returned, std::string(c.name) + ": exception " + Hr(exception));
		if (FAILED(hr) && &c == cases) {
			return; // no graphics device that can show video
		}
		CHECK_MSG(SUCCEEDED(hr), std::string(c.name) + ": connecting failed: " + Hr(hr));
		REQUIRE(SUCCEEDED(hr));

		long left = 0, top = 0, width = 0, height = 0;
		CHECK_EQ(video->GetSourcePosition(&left, &top, &width, &height), S_OK);
		const RECT used = { left, top, left + width, top + height };
		CHECK_MSG(EqualRect(&used, &c.expected), std::format("{}: {},{} {}x{}", c.name, left, top, width, height));

		input->Disconnect();
		filter->pin.Disconnect();
	}
}
