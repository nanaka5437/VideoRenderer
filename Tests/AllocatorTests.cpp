/*
 * Tests for CCustomAllocator (Source/CustomAllocator.cpp) (fork addition).
 *
 * The renderer proposes a media type with its preferred stride to the upstream filter, and the
 * allocator must hand out buffers large enough for it, keep that size across a failed
 * SetProperties (the caller retries), and attach the new media type to delivered samples.
 */

#include "stdafx.h"
#include "CustomAllocator.h"
#include "Helper.h"
#include "TestFramework.h"
#include "TestEnv.h"

namespace {

// NV12 VIDEOINFOHEADER2 media type whose BITMAPINFOHEADER asks for imageSize bytes.
CMediaType MakeNV12Type(LONG width, LONG height, DWORD imageSize)
{
	CMediaType mt;
	mt.SetType(&MEDIATYPE_Video);
	mt.SetSubtype(&MEDIASUBTYPE_NV12);
	mt.SetFormatType(&FORMAT_VideoInfo2);
	auto vih2 = (VIDEOINFOHEADER2*)mt.AllocFormatBuffer(sizeof(VIDEOINFOHEADER2));
	ZeroMemory(vih2, sizeof(VIDEOINFOHEADER2));
	vih2->bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
	vih2->bmiHeader.biWidth = width;
	vih2->bmiHeader.biHeight = height;
	vih2->bmiHeader.biPlanes = 1;
	vih2->bmiHeader.biBitCount = 12;
	vih2->bmiHeader.biCompression = MAKEFOURCC('N', 'V', '1', '2');
	vih2->bmiHeader.biSizeImage = imageSize;
	vih2->dwPictAspectRatioX = width;
	vih2->dwPictAspectRatioY = height;
	mt.SetSampleSize(imageSize);
	return mt;
}

CComPtr<CCustomAllocator> MakeAllocator()
{
	HRESULT hr = S_OK;
	CComPtr<CCustomAllocator> alloc = new(std::nothrow) CCustomAllocator(L"Test custom allocator", nullptr, &hr);
	if (FAILED(hr)) {
		alloc.Release();
	}
	return alloc;
}

ALLOCATOR_PROPERTIES Props(long cBuffers, long cbBuffer, long cbAlign = 1)
{
	ALLOCATOR_PROPERTIES p = {};
	p.cBuffers = cBuffers;
	p.cbBuffer = cbBuffer;
	p.cbAlign = cbAlign;
	return p;
}

const DWORD kProposedSize = 1920 * 1088 * 3 / 2; // padded stride/height proposed by the renderer

} // namespace

TEST(CustomAllocator_ProposedSizeRaisesSmallerRequest)
{
	auto alloc = MakeAllocator();
	REQUIRE(alloc);
	alloc->SetNewMediaType(MakeNV12Type(1920, 1080, kProposedSize));

	auto req = Props(2, 1920 * 1080 * 3 / 2);
	ALLOCATOR_PROPERTIES actual = {};
	CHECK_EQ(alloc->SetProperties(&req, &actual), S_OK);
	CHECK_EQ(actual.cbBuffer, (long)kProposedSize);
	CHECK_EQ(req.cbBuffer, 1920L * 1080 * 3 / 2); // the caller's request is not modified
}

TEST(CustomAllocator_LargerRequestIsKept)
{
	auto alloc = MakeAllocator();
	REQUIRE(alloc);
	alloc->SetNewMediaType(MakeNV12Type(1920, 1080, kProposedSize));

	auto req = Props(2, kProposedSize + 4096);
	ALLOCATOR_PROPERTIES actual = {};
	CHECK_EQ(alloc->SetProperties(&req, &actual), S_OK);
	CHECK_EQ(actual.cbBuffer, (long)kProposedSize + 4096);
}

TEST(CustomAllocator_ProposalSurvivesRejectedRequest)
{
	auto alloc = MakeAllocator();
	REQUIRE(alloc);
	alloc->SetNewMediaType(MakeNV12Type(1920, 1080, kProposedSize));

	auto bad = Props(2, 1000, 0); // CMemAllocator rejects a zero alignment with VFW_E_BADALIGN
	ALLOCATOR_PROPERTIES actual = {};
	CHECK_EQ(alloc->SetProperties(&bad, &actual), VFW_E_BADALIGN);

	auto retry = Props(2, 1000);
	CHECK_EQ(alloc->SetProperties(&retry, &actual), S_OK);
	CHECK_EQ(actual.cbBuffer, (long)kProposedSize);
}

TEST(CustomAllocator_ProposalIsConsumedOnSuccess)
{
	auto alloc = MakeAllocator();
	REQUIRE(alloc);
	alloc->SetNewMediaType(MakeNV12Type(1920, 1080, kProposedSize));

	auto req = Props(2, 1000);
	ALLOCATOR_PROPERTIES actual = {};
	CHECK_EQ(alloc->SetProperties(&req, &actual), S_OK);
	CHECK_EQ(alloc->SetProperties(&req, &actual), S_OK);
	CHECK_EQ(actual.cbBuffer, 1000L);
}

TEST(CustomAllocator_ClearDropsProposal)
{
	auto alloc = MakeAllocator();
	REQUIRE(alloc);
	alloc->SetNewMediaType(MakeNV12Type(1920, 1080, kProposedSize));
	alloc->ClearNewMediaType();

	auto req = Props(2, 1000);
	ALLOCATOR_PROPERTIES actual = {};
	CHECK_EQ(alloc->SetProperties(&req, &actual), S_OK);
	CHECK_EQ(actual.cbBuffer, 1000L);
}

TEST(CustomAllocator_SamplesCarryNewMediaType)
{
	auto alloc = MakeAllocator();
	REQUIRE(alloc);
	alloc->SetNewMediaType(MakeNV12Type(1920, 1080, kProposedSize));

	auto req = Props(2, 1000);
	ALLOCATOR_PROPERTIES actual = {};
	REQUIRE(alloc->SetProperties(&req, &actual) == S_OK);
	REQUIRE(alloc->Commit() == S_OK);

	{
		CComPtr<IMediaSample> sample;
		REQUIRE(alloc->GetBuffer(&sample, nullptr, nullptr, 0) == S_OK);
		CHECK_EQ(sample->GetSize(), (long)kProposedSize);

		AM_MEDIA_TYPE* pmt = nullptr;
		CHECK_EQ(sample->GetMediaType(&pmt), S_OK);
		if (pmt) {
			CHECK(pmt->subtype == MEDIASUBTYPE_NV12);
			const auto pBIH = GetBIHfromVIHs(pmt);
			CHECK(pBIH && pBIH->biSizeImage == kProposedSize);
			DeleteMediaType(pmt);
		}
	}

	alloc->ClearNewMediaType();
	{
		CComPtr<IMediaSample> sample;
		REQUIRE(alloc->GetBuffer(&sample, nullptr, nullptr, 0) == S_OK);
		AM_MEDIA_TYPE* pmt = nullptr;
		CHECK_EQ(sample->GetMediaType(&pmt), S_FALSE);
		if (pmt) {
			DeleteMediaType(pmt);
		}
	}

	CHECK_EQ(alloc->Decommit(), S_OK);
}
