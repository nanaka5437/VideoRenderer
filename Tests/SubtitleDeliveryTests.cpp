#include "stdafx.h"
#include "TestFramework.h"
#include "SubPic/XySubPicProvider.h"

namespace {

class DelayedProvider final : public CUnknown, public ISubRenderProvider {
	LPVOID firstContext = nullptr;
public:
	CXySubPicProvider* consumer = nullptr;
	DelayedProvider() : CUnknown(L"DelayedProvider", nullptr) {}
	DECLARE_IUNKNOWN;
	STDMETHODIMP RequestFrame(REFERENCE_TIME start, REFERENCE_TIME stop, LPVOID context) override {
		if (start == 0) {
			firstContext = context;
		} else if (start == 1) {
			// The first reply arrives during the second request.
			consumer->DeliverFrame(0, 1, firstContext, nullptr);
		} else {
			consumer->DeliverFrame(start, stop, context, nullptr);
		}
		return S_OK;
	}
	STDMETHODIMP Disconnect() override { return S_OK; }
	STDMETHODIMP GetBool(LPCSTR field, bool      *value) override { return E_NOTIMPL; }
	STDMETHODIMP GetInt(LPCSTR field, int       *value) override { return E_NOTIMPL; }
	STDMETHODIMP GetSize(LPCSTR field, SIZE      *value) override { return E_NOTIMPL; }
	STDMETHODIMP GetRect(LPCSTR field, RECT      *value) override { return E_NOTIMPL; }
	STDMETHODIMP GetUlonglong(LPCSTR field, ULONGLONG *value) override { return E_NOTIMPL; }
	STDMETHODIMP GetDouble(LPCSTR field, double    *value) override { return E_NOTIMPL; }
	STDMETHODIMP GetString(LPCSTR field, LPWSTR    *value, int *chars) override { return E_NOTIMPL; }
	STDMETHODIMP GetBin(LPCSTR field, LPVOID    *value, int *size ) override { return E_NOTIMPL; }
	STDMETHODIMP SetBool(LPCSTR field, bool      value) override { return E_NOTIMPL; }
	STDMETHODIMP SetInt(LPCSTR field, int       value) override { return E_NOTIMPL; }
	STDMETHODIMP SetSize(LPCSTR field, SIZE      value) override { return E_NOTIMPL; }
	STDMETHODIMP SetRect(LPCSTR field, RECT      value) override { return E_NOTIMPL; }
	STDMETHODIMP SetUlonglong(LPCSTR field, ULONGLONG value) override { return E_NOTIMPL; }
	STDMETHODIMP SetDouble(LPCSTR field, double    value) override { return E_NOTIMPL; }
	STDMETHODIMP SetString(LPCSTR field, LPWSTR    value, int chars) override { return E_NOTIMPL; }
	STDMETHODIMP SetBin(LPCSTR field, LPVOID    value, int size ) override { return E_NOTIMPL; }
};

} // namespace

TEST(Subtitle_LateDeliveryDoesNotCompleteNextRequest)
{
	auto provider = new DelayedProvider;
	CXySubPicProvider consumer(provider);
	provider->consumer = &consumer;
	CHECK_EQ(consumer.RequestFrame(0, 1, 0), E_ABORT);
	CHECK_EQ(consumer.RequestFrame(1, 2, 0), E_ABORT);
	CHECK_EQ(consumer.RequestFrame(2, 3, 0), S_OK);
}
