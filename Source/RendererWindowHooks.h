#pragma once

#include <atomic>
#include "RendererHook.h"
#include "Utils/Util.h"

// Both backends use the same user32 entry points. A new backend may start
// while the previous backend still has a callback in flight.
namespace RendererWindowHooks {
	inline std::atomic<DWORD> initThread = 0;
	inline std::atomic_bool presenting = false;
	inline std::atomic_bool creatingSwapChain = false;
	inline std::atomic<HWND> window = nullptr;

	inline bool IsInitVPThread()
	{
		return initThread.load(std::memory_order_relaxed) == GetCurrentThreadId();
	}

	inline RendererHook position(&SetWindowPos);
	inline RendererHook windowLong(&SetWindowLongA);

	inline BOOL WINAPI OnSetWindowPos(HWND hwnd, HWND after, int x, int y, int cx, int cy, UINT flags)
	{
		decltype(position)::Call call(position);
		if (IsInitVPThread() || (presenting && window == hwnd)) {
			DLog(L"Using asynchronous SetWindowPos during video processing");
			flags |= SWP_ASYNCWINDOWPOS;
		}
		return call.Original()(hwnd, after, x, y, cx, cy, flags);
	}

	inline LONG WINAPI OnSetWindowLongA(HWND hwnd, int index, LONG value)
	{
		decltype(windowLong)::Call call(windowLong);
		if (IsInitVPThread() || (creatingSwapChain && window == hwnd)) {
			DLog(L"Blocking SetWindowLongA during video initialization");
			return 0L;
		}
		return call.Original()(hwnd, index, value);
	}

	inline void Acquire()
	{
		const bool pos = position.Acquire(OnSetWindowPos);
		const bool style = windowLong.Acquire(OnSetWindowLongA);
		DLogIf(!pos || !style, L"Failed to install renderer window hooks");
	}

	inline void Release()
	{
		position.Release();
		windowLong.Release();
	}
}
