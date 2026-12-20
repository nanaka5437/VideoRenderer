#include "stdafx.h"
#include "TestFramework.h"
#include "SubPic/SubPicImpl.h"
#include "SubPic/XySubPicQueueImpl.h"

namespace {

class Surface final : public CSubPicImpl {
	BYTE pixels[16 * 4] = {};
public:
	Surface() { m_maxsize = CSize(16, 1); }
	STDMETHODIMP_(void*) GetObject() override { return pixels; }
	STDMETHODIMP GetDesc(SubPicDesc& d) override {
		d.w = 16;
		d.h = 1;
		d.bpp = 32;
		d.pitch = sizeof(pixels);
		d.bits = pixels;
		return S_OK;
	}
	STDMETHODIMP ClearDirtyRect() override { ZeroMemory(pixels, sizeof(pixels)); return S_OK; }
	STDMETHODIMP Lock(SubPicDesc& d) override { return GetDesc(d); }
	STDMETHODIMP Unlock(RECT* rect) override { return SetDirtyRect(rect); }
	STDMETHODIMP AlphaBlt(RECT*, RECT*, SubPicDesc*) override { return E_NOTIMPL; }
};

class Allocator final : public CSubPicAllocatorImpl {
public:
	Allocator() : CSubPicAllocatorImpl(CSize(16, 1), false) {}
	bool Alloc(bool, ISubPic** pic) override {
		*pic = new Surface;
		(*pic)->AddRef();
		return true;
	}
};

class Bitmap final : public CUnknown, public ISubRenderFrame {
	DWORD pixel = 0xffffffff;
	LONG x;
public:
	Bitmap(LONG x) : CUnknown(L"Bitmap", nullptr), x(x) {}
	DECLARE_IUNKNOWN;
	STDMETHODIMP GetOutputRect(RECT* r) override { *r = {0, 0, 16, 1}; return S_OK; }
	STDMETHODIMP GetClipRect(RECT* r) override { return GetOutputRect(r); }
	STDMETHODIMP GetBitmapCount(int* count) override { *count = 1; return S_OK; }
	STDMETHODIMP GetBitmap(int, ULONGLONG* id, POINT* pos, SIZE* size, LPCVOID* data, int* pitch) override {
		if (id) *id = 0;
		if (pos) *pos = {x, 0};
		if (size) *size = {1, 1};
		if (data) *data = &pixel;
		if (pitch) *pitch = 4;
		return S_OK;
	}
};

class MovingSubtitle final : public CXySubPicProvider {
public:
	MovingSubtitle() : CXySubPicProvider(nullptr) {}
	STDMETHODIMP RequestFrame(REFERENCE_TIME start, REFERENCE_TIME stop, DWORD) override {
		return DeliverFrame(start, stop, nullptr, new Bitmap(start ? 10 : 0));
	}
};

} // namespace

TEST(Subtitle_SameBitmapMoves)
{
	HRESULT hr;
	CXySubPicQueueNoThread queue(new Allocator, &hr);
	REQUIRE(SUCCEEDED(hr));
	REQUIRE(SUCCEEDED(queue.SetSubPicProvider(new MovingSubtitle)));
	for (int i = 0; i < 2; ++i) {
		CComPtr<ISubPic> pic;
		REQUIRE(queue.LookupSubPic(i * 400000, pic));
		RECT dirty = {};
		REQUIRE(SUCCEEDED(pic->GetDirtyRect(&dirty)));
		CHECK_EQ(dirty.left, i * 10);
		CHECK_EQ(static_cast<BYTE*>(pic->GetObject())[10 * i * 4], 255);
	}
}
