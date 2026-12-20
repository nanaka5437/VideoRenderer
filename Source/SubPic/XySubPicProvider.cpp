/*
 * (C) 2006-2018 see Authors.txt
 *
 * This file is part of MPC-BE.
 *
 * MPC-BE is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 3 of the License, or
 * (at your option) any later version.
 *
 * MPC-BE is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 *
 */

#include "stdafx.h"
#include <atomic>
#include "Utils/Util.h"
#include "XySubPicProvider.h"

CXySubPicProvider::CXySubPicProvider(ISubRenderProvider* provider)
	: CUnknown(L"CXySubPicProvider", NULL)
	, m_pSubRenderProvider(provider)
	, m_pSubFrame(NULL)
	, m_rtStart(0)
	, m_rtStop(0)
{
	m_hEvtDelivered = CreateEventW(NULL, false, false, NULL);
}

CXySubPicProvider::~CXySubPicProvider()
{
	if (m_hEvtDelivered) {
		CloseHandle(m_hEvtDelivered);
	}
}

STDMETHODIMP CXySubPicProvider::NonDelegatingQueryInterface(REFIID riid, void** ppv)
{
	return
		QI(ISubPicProvider)
		QI(IXyCompatProvider)
		__super::NonDelegatingQueryInterface(riid, ppv);
}

// IXyCompatProvider

STDMETHODIMP CXySubPicProvider::DeliverFrame(REFERENCE_TIME start, REFERENCE_TIME stop, LPVOID context, ISubRenderFrame* subtitleFrame)
{
	{
		CAutoLock cAutoLock(&m_csSubFrame);
		if (context != m_requestContext) {
			return S_FALSE; // Late delivery from an earlier request.
		}
		m_rtStart = start;
		m_rtStop = stop;
		m_pSubFrame = subtitleFrame;
		SetEvent(m_hEvtDelivered);
	}
	return S_OK;
}

STDMETHODIMP CXySubPicProvider::RequestFrame(REFERENCE_TIME start, REFERENCE_TIME stop, DWORD timeout)
{
	if (!m_pSubRenderProvider || !m_hEvtDelivered) {
		return E_FAIL;
	}

	// The provider echoes this opaque cookie, even for a frame with no subtitles.
	// Use a process-wide sequence so that reconnecting does not reuse the last cookie.
	static std::atomic<ULONG_PTR> sequence{0};
	CAutoLock requestLock(&m_csSubRenderProvider);
	LPVOID context;
	do {
		context = reinterpret_cast<LPVOID>(++sequence);
	} while (!context);
	{
		CAutoLock frameLock(&m_csSubFrame);
		ResetEvent(m_hEvtDelivered);
		m_requestContext = context;
	}

	// Synchronous providers may call DeliverFrame before RequestFrame returns.
	HRESULT hr = m_pSubRenderProvider->RequestFrame(start, stop, context);
	if (SUCCEEDED(hr)) {
		hr = WaitForSingleObject(m_hEvtDelivered, timeout) == WAIT_OBJECT_0 ? S_OK : E_ABORT;
	}
	CAutoLock frameLock(&m_csSubFrame);
	m_requestContext = nullptr;
	return hr;
}

STDMETHODIMP CXySubPicProvider::GetBitmapInfo(ULONGLONG* id, POINT* position)
{
	CComPtr<ISubRenderFrame> pSubFrame;
	{
		CAutoLock cAutoLock(&m_csSubFrame);
		pSubFrame = m_pSubFrame;
	}
	return pSubFrame ? pSubFrame->GetBitmap(0, id, position, NULL, NULL, NULL) : E_FAIL;
}

// ISubPicProvider

STDMETHODIMP CXySubPicProvider::Lock()
{
	m_csSubRenderProvider.Lock();
	return S_OK;
}

STDMETHODIMP CXySubPicProvider::Unlock()
{
	m_csSubRenderProvider.Unlock();
	return S_OK;
}

STDMETHODIMP CXySubPicProvider::Render(SubPicDesc& spd, REFERENCE_TIME rt, double fps, RECT& bbox)
{
	if (spd.bpp != 32) {
		ASSERT(FALSE);
		return E_INVALIDARG;
	}

	CComPtr<ISubRenderFrame> pSubFrame;
	REFERENCE_TIME rtStart, rtStop;
	{
		CAutoLock cAutoLock(&m_csSubFrame);
		pSubFrame = m_pSubFrame;
		rtStart = m_rtStart;
		rtStop = m_rtStop;
	}

	if (!pSubFrame || (rtStart > rt || rt >= rtStop)) {
		return E_FAIL;
	}

	POINT p;
	SIZE sz;
	BYTE* s;
	int pitch;
	HRESULT hr = pSubFrame->GetBitmap(0, NULL, &p, &sz, (LPCVOID*)(&s), &pitch);
	if (FAILED(hr)) {
		return hr;
	}

	CRect rcDirty;
	if (rcDirty.IntersectRect(CRect(p, sz), CRect(0, 0, spd.w, spd.h))) {
		int w = rcDirty.Width(), h = rcDirty.Height();
		s += (rcDirty.top - p.y) * pitch + (rcDirty.left - p.x) * 4;
		BYTE* d = spd.bits + spd.pitch * rcDirty.top + rcDirty.left * 4; // move pointer to dirty rect
		for (ptrdiff_t j = 0; j < h; j++, s += pitch, d += spd.pitch) {
			memcpy(d, s, w * 4);
		}
	}

	bbox = rcDirty;
	return S_OK;
}

STDMETHODIMP CXySubPicProvider::GetTextureSize(POSITION pos, SIZE& MaxTextureSize, SIZE& VirtualSize, POINT& VirtualTopLeft)
{
	CComPtr<ISubRenderFrame> pSubFrame;
	{
		CAutoLock cAutoLock(&m_csSubFrame);
		pSubFrame = m_pSubFrame;
	}

	CRect outputRect, clipRect;
	if (pSubFrame && SUCCEEDED(pSubFrame->GetOutputRect(&outputRect)) && SUCCEEDED(pSubFrame->GetClipRect(&clipRect))) {
		MaxTextureSize = outputRect.Size();
		VirtualSize = clipRect.Size();
		VirtualTopLeft = clipRect.TopLeft();
		return S_OK;
	}
	return E_FAIL;
}
