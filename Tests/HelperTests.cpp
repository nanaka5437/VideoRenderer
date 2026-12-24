/*
 * Tests for the frame copy / conversion functions in Source/Helper.cpp (fork addition).
 *
 * Every case uses the row pitches these functions get in practice (DIB rows aligned to 4 bytes,
 * v210 rows padded to 48 pixels, r210 rows padded to 64 pixels, GPU rows wider than the image),
 * compares the output with an independent reference, and places both buffers so that the byte
 * after the last row is a guard page: reading or writing past a row of the last line fails.
 */

#include "stdafx.h"
#include "Helper.h"
#include "DX9Helper.h"
#include "TestFramework.h"
#include "TestEnv.h"

using namespace testenv;

namespace {

struct CopyCase {
	const char* fnName;
	CopyFrameDataFn fn;
	UINT width;
	UINT lines;
	UINT srcPitch;
	UINT dstPitch;
};

std::string Describe(const CopyCase& c)
{
	return std::string(c.fnName) + " width=" + std::to_string(c.width) + " lines=" + std::to_string(c.lines)
		+ " src_pitch=" + std::to_string(c.srcPitch) + " dst_pitch=" + std::to_string(c.dstPitch);
}

// Runs one copy and checks each row with checkRow(srcRow, dstRow), which returns the index of
// the first wrong pixel/component or -1.
template <typename CheckRow>
void RunCopyCase(const CopyCase& c, CheckRow checkRow)
{
	GuardedBuffer src(size_t(c.srcPitch) * c.lines);
	GuardedBuffer dst(size_t(c.dstPitch) * c.lines);
	REQUIRE(src.valid() && dst.valid());

	FillPattern(src.data(), src.size(), c.width * 131 + c.srcPitch);
	memset(dst.data(), 0xCD, dst.size());

	unsigned long code = 0;
	const bool ok = tf::RunGuarded([&] {
		c.fn(c.lines, dst.data(), c.dstPitch, src.data(), (int)c.srcPitch);
	}, &code);
	if (!ok) {
		char hex[16];
		sprintf_s(hex, "0x%08lX", code);
		CHECK_MSG(false, Describe(c) + " : exception " + hex + " (read or write past the buffer)");
		return;
	}

	for (UINT y = 0; y < c.lines; y++) {
		const int bad = checkRow(src.data() + size_t(y) * c.srcPitch, dst.data() + size_t(y) * c.dstPitch);
		if (bad >= 0) {
			CHECK_MSG(false, Describe(c) + " : wrong output at row " + std::to_string(y) + ", index " + std::to_string(bad));
			return;
		}
	}
}

bool HasSSSE3()
{
	int info[4];
	__cpuid(info, 1);
	return (info[2] & (1 << 9)) != 0;
}

const UINT kSmallWidths[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 33 };
const UINT kLines = 3;

} // namespace

//
// RGB24 -> BGRX32 (DIB rows aligned to 4 bytes)
//

static void TestRGB24(const char* name, CopyFrameDataFn fn)
{
	for (UINT w : kSmallWidths) {
		const UINT srcPitch = AlignUp(w * 3, 4);
		for (UINT dstPitch : { w * 4, AlignUp(w * 4, 64) }) {
			RunCopyCase({ name, fn, w, kLines, srcPitch, dstPitch }, [w](const BYTE* s, const BYTE* d) {
				for (UINT i = 0; i < w; i++) {
					if (memcmp(d + i * 4, s + i * 3, 3) != 0) return (int)i;
				}
				return -1;
			});
		}
	}
}

TEST(DX9_plane_upload_stops_at_first_error)
{
	const BYTE frame[48] = {};
	for (const bool planar : {false, true}) {
		const DX9PlaneConfig planes = {D3DFMT_L8, planar ? D3DFMT_L8 : D3DFMT_A8L8,
			planar ? D3DFMT_L8 : D3DFMT_UNKNOWN, 2, 2};
		const UINT count = planar ? 3 : 2;
		// The last iteration uploads all planes successfully.
		for (UINT failAt = 0; failAt <= count; ++failAt) {
			UINT calls = 0;
			const HRESULT hr = UploadDX9Planes(planes, frame, 4, 8,
				[&](UINT plane, const BYTE* src, UINT lines, UINT pitch) -> HRESULT {
					CHECK(plane == calls);
					++calls;
					CHECK(src == frame + (plane == 0 ? 0 : plane == 1 ? 32 : 40));
					CHECK(lines == (plane == 0 ? 4u : 2u));
					CHECK(pitch == (plane && planar ? 4u : 8u));
					return plane == failAt ? D3DERR_DEVICELOST : S_OK;
				});
			CHECK(hr == (failAt < count ? D3DERR_DEVICELOST : S_OK));
			CHECK(calls == (failAt < count ? failAt + 1 : count));
		}
	}
}

TEST(CopyFrameRGB24_rows)
{
	TestRGB24("CopyFrameRGB24", CopyFrameRGB24);
}

TEST(CopyFrameRGB24_SSSE3_rows)
{
	if (!HasSSSE3()) {
		std::printf("    (skipped: no SSSE3)\n");
		return;
	}
	TestRGB24("CopyFrameRGB24_SSSE3", CopyFrameRGB24_SSSE3);
}

//
// RGB48 / BGR48 -> 64-bit pixels (alpha is not compared)
//

static void TestRGB48(const char* name, CopyFrameDataFn fn)
{
	for (UINT w : kSmallWidths) {
		const UINT srcPitch = AlignUp(w * 6, 4);
		for (UINT dstPitch : { w * 8, AlignUp(w * 8, 64) }) {
			RunCopyCase({ name, fn, w, kLines, srcPitch, dstPitch }, [w](const BYTE* s, const BYTE* d) {
				for (UINT i = 0; i < w; i++) {
					if (memcmp(d + i * 8, s + i * 6, 6) != 0) return (int)i;
				}
				return -1;
			});
		}
	}
}

TEST(CopyFrameRGB48_rows)
{
	TestRGB48("CopyFrameRGB48", CopyFrameRGB48);
}

TEST(CopyFrameRGB48_SSSE3_rows)
{
	if (!HasSSSE3()) {
		std::printf("    (skipped: no SSSE3)\n");
		return;
	}
	TestRGB48("CopyFrameRGB48_SSSE3", CopyFrameRGB48_SSSE3);
}

TEST(CopyFrameBGR48_rows)
{
	for (UINT w : kSmallWidths) {
		const UINT srcPitch = AlignUp(w * 6, 4);
		for (UINT dstPitch : { w * 8, AlignUp(w * 8, 64) }) {
			RunCopyCase({ "CopyFrameBGR48", CopyFrameBGR48, w, kLines, srcPitch, dstPitch }, [w](const BYTE* s, const BYTE* d) {
				for (UINT i = 0; i < w; i++) {
					const BYTE* p = s + i * 6;
					const BYTE* q = d + i * 8;
					if (Rd16(q) != Rd16(p + 4) || Rd16(q + 2) != Rd16(p + 2) || Rd16(q + 4) != Rd16(p)) return (int)i;
				}
				return -1;
			});
		}
	}
}

TEST(HDR10_luminance_replaces_stale_MaxCLL)
{
	HDR10Luminance peak;
	peak.Update(4000, 4000);
	peak.Update(1000, 0);
	CHECK(peak.mastering == 1000 && peak.maxCLL == 0);
	peak.Update(0, 700);
	CHECK(peak.mastering == 1000 && peak.maxCLL == 700);
	peak = {};
	CHECK(peak.mastering == 0 && peak.maxCLL == 0);
}

//
// v210 -> Y210. Rows are padded to 48 pixels (128 bytes); the Y210 row is width * 4 bytes.
// The v210 component stream is Cb0 Y0 Cr0 Y1 Cb1 Y2 ..., three 10-bit components per word;
// Y210 is Y0 Cb0 Y1 Cr0 ..., so output component k is stream component k ^ 1, shifted to 16 bits.
//

TEST(CopyFrameV210_rows)
{
	for (UINT w : { 2u, 4u, 6u, 8u, 10u, 12u, 14u, 16u, 1280u, 1920u }) {
		const UINT srcPitch = AlignUp(w, 48) / 48 * 128;
		const UINT dstPitch = w * 4;
		RunCopyCase({ "CopyFrameV210", CopyFrameV210, w, kLines, srcPitch, dstPitch }, [w](const BYTE* s, const BYTE* d) {
			for (UINT k = 0; k < w * 2; k++) {
				const UINT sk = k ^ 1;
				const uint32_t comp = (Rd32(s + (sk / 3) * 4) >> (10 * (sk % 3))) & 0x3ff;
				if (Rd16(d + k * 2) != (uint16_t)(comp << 6)) return (int)k;
			}
			return -1;
		});
	}
}

//
// r210 (big-endian, R/G/B in bits 29-20/19-10/9-0) -> R10G10B10A2. Rows are padded to 64 pixels.
//

TEST(CopyFrameR210_rows)
{
	for (UINT w : { 1u, 2u, 3u, 5u, 8u, 63u, 64u, 65u, 100u }) {
		const UINT srcPitch = AlignUp(w, 64) * 4;
		const UINT dstPitch = w * 4;
		RunCopyCase({ "CopyFrameR210", CopyFrameR210, w, kLines, srcPitch, dstPitch }, [w](const BYTE* s, const BYTE* d) {
			for (UINT i = 0; i < w; i++) {
				const uint32_t v = _byteswap_ulong(Rd32(s + i * 4));
				const uint32_t r = (v >> 20) & 0x3ff, g = (v >> 10) & 0x3ff, b = v & 0x3ff;
				if (Rd32(d + i * 4) != (r | (g << 10) | (b << 20))) return (int)i;
			}
			return -1;
		});
	}
}

//
// R10G10B10A2 GPU readback -> DIB (GetDisplayedImage). The GPU row is wider than the DIB row.
//

static void TestR10ToDib(const char* name, CopyFrameDataFn fn, UINT dstBpp)
{
	for (UINT w : { 1u, 2u, 3u, 5u, 7u, 9u, 1366u }) {
		const UINT srcPitch = AlignUp(w * 4, 256);
		const UINT dstPitch = AlignUp(w * dstBpp / 8, 4);
		RunCopyCase({ name, fn, w, kLines, srcPitch, dstPitch }, [w, dstBpp](const BYTE* s, const BYTE* d) {
			for (UINT i = 0; i < w; i++) {
				const uint32_t t = Rd32(s + i * 4);
				const uint32_t r = t & 0x3ff, g = (t >> 10) & 0x3ff, b = (t >> 20) & 0x3ff;
				if (dstBpp == 32) {
					const uint32_t expected = (b >> 2) | ((g >> 2) << 8) | ((r >> 2) << 16) | 0xff000000u;
					if (Rd32(d + i * 4) != expected) return (int)i;
				} else {
					const BYTE* q = d + i * (dstBpp / 8);
					if (Rd16(q) != (uint16_t)(b << 6) || Rd16(q + 2) != (uint16_t)(g << 6) || Rd16(q + 4) != (uint16_t)(r << 6)) return (int)i;
					if (dstBpp == 64 && Rd16(q + 6) != 0xffff) return (int)i;
				}
			}
			return -1;
		});
	}
}

TEST(ConvertR10G10B10A2toBGR32_rows)
{
	TestR10ToDib("ConvertR10G10B10A2toBGR32", ConvertR10G10B10A2toBGR32, 32);
}

TEST(ConvertR10G10B10A2toBGR48_rows)
{
	TestR10ToDib("ConvertR10G10B10A2toBGR48", ConvertR10G10B10A2toBGR48, 48);
}

TEST(ConvertR10G10B10A2toBGR64_rows)
{
	TestR10ToDib("ConvertR10G10B10A2toBGR64", ConvertR10G10B10A2toBGR64, 64);
}

//
// CopyPlaneAsIs: the row copied is min(src, dst) bytes.
//

TEST(CopyPlaneAsIs_rows)
{
	for (UINT w : { 1u, 3u, 64u, 1000u }) {
		for (const auto& p : { std::pair<UINT, UINT>{ w, w }, { w + 13, w }, { w, w + 13 } }) {
			const UINT rowBytes = std::min(p.first, p.second);
			RunCopyCase({ "CopyPlaneAsIs", CopyPlaneAsIs, w, kLines, p.first, p.second }, [rowBytes](const BYTE* s, const BYTE* d) {
				for (UINT i = 0; i < rowBytes; i++) {
					if (d[i] != s[i]) return (int)i;
				}
				return -1;
			});
		}
	}
}

TEST(CopyFrame_DstPitchBounds)
{
	for (UINT w : { 1u, 7u, 33u }) {
		const UINT srcPitch8 = (w + 4) * 8;
		const UINT dstPitch8 = w * 8;
		RunCopyCase({ "CopyFrameBGRA64", CopyFrameBGRA64, w, kLines, srcPitch8, dstPitch8 }, [](const BYTE*, const BYTE*) { return -1; });
		RunCopyCase({ "CopyFrameB64A",   CopyFrameB64A,   w, kLines, srcPitch8, dstPitch8 }, [](const BYTE*, const BYTE*) { return -1; });

		const UINT srcPitch4 = (w + 4) * 4;
		const UINT dstPitch4 = w * 4;
		RunCopyCase({ "CopyFrameY410", CopyFrameY410, w, kLines, srcPitch4, dstPitch4 }, [](const BYTE*, const BYTE*) { return -1; });
		RunCopyCase({ "CopyFrameR10k", CopyFrameR10k, w, kLines, srcPitch4, dstPitch4 }, [](const BYTE*, const BYTE*) { return -1; });

		const UINT srcPitch2 = (w + 4) * 2;
		const UINT dstPitch2 = w * 2;
		RunCopyCase({ "CopyPlane10to16", CopyPlane10to16, w, kLines, srcPitch2, dstPitch2 }, [w](const BYTE* s, const BYTE* d) {
			for (UINT i = 0; i < w; i++) {
				if (Rd16(d + i * 2) != (uint16_t)(Rd16(s + i * 2) << 6)) return (int)i;
			}
			return -1;
		});
	}

	// CopyFrameYV12 with wider src_pitch than dst_pitch
	const UINT srcPitch = 48;
	const UINT dstPitch = 32;
	const UINT lines = 6; // 4 luma + 2 chroma pairs
	GuardedBuffer src(size_t(srcPitch) * lines);
	GuardedBuffer dst(size_t(dstPitch) * lines);
	REQUIRE(src.valid() && dst.valid());
	FillPattern(src.data(), src.size(), 913);
	memset(dst.data(), 0xCD, dst.size());
	unsigned long code = 0;
	CHECK(tf::RunGuarded([&] {
		CopyFrameYV12(lines, dst.data(), dstPitch, src.data(), (int)srcPitch);
	}, &code));
}

TEST(GetBIHfromVIHs_RejectsInvalidFormat)
{
	CHECK(GetBIHfromVIHs(nullptr) == nullptr);

	AM_MEDIA_TYPE mt = {};
	mt.formattype = FORMAT_VideoInfo2;
	mt.pbFormat = nullptr;
	mt.cbFormat = sizeof(VIDEOINFOHEADER2);
	CHECK(GetBIHfromVIHs(&mt) == nullptr);

	VIDEOINFOHEADER2 vih2 = {};
	mt.pbFormat = reinterpret_cast<BYTE*>(&vih2);
	mt.cbFormat = sizeof(VIDEOINFOHEADER2) - 1;
	CHECK(GetBIHfromVIHs(&mt) == nullptr);

	mt.cbFormat = sizeof(VIDEOINFOHEADER2);
	CHECK(GetBIHfromVIHs(&mt) == &vih2.bmiHeader);

	DXVA2_ExtendedFormat exFmt = {};
	exFmt.VideoTransferMatrix = MFVideoTransferMatrix_BT2020_12;
	mp_colorspace csp = {};
	set_colorspace(exFmt, csp);
	CHECK(csp.space == MP_CSP_BT_2020_NC);
}

// The statistics show these names. Media Foundation defines the values up to 13 (Display P3).
TEST(GetExtendedFormatString_NamesAllPrimaries)
{
	const auto name = [](const UINT primaries) {
		DXVA2_ExtendedFormat exFmt = {};
		exFmt.VideoPrimaries = primaries;
		LPCSTR strs[6] = {};
		GetExtendedFormatString(strs, exFmt, CS_YUV);
		return std::string(strs[4] ? strs[4] : "");
	};

	for (UINT primaries = DXVA2_VideoPrimaries_BT709; primaries <= 13; primaries++) {
		CHECK_MSG(name(primaries) != "invalid", "no name for primaries " + std::to_string(primaries));
	}
	CHECK_EQ(name(MFVideoPrimaries_BT2020), std::string("BT.2020"));
	CHECK_EQ(name(MFVideoPrimaries_DCI_P3), std::string("DCI-P3"));
	CHECK_EQ(name(14), std::string("invalid"));
}

TEST(StringUtil_EdgeCases)
{
	std::string s = "foo bar";
	str_replace(s, "", "x");
	CHECK(s == "foo bar");
	str_replace(s, "foo", "");
	CHECK(s == " bar");

	std::string only = "foo";
	str_replace(only, "foo", "");
	CHECK(only.empty());

	std::wstring ws = L"FOO\u3042BAR";
	str_tolower(ws);
	CHECK(ws == L"foo\u3042bar");
	str_toupper(ws);
	CHECK(ws == L"FOO\u3042BAR");
	str_replace(ws, L"FOO", L"");
	CHECK(ws == L"\u3042BAR");

	CHECK(str_trim(std::string_view(" \xC3\xA9 ")) == "\xC3\xA9");
}
