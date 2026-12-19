#pragma once

#include <mutex>
#include "../external/minhook/include/MinHook.h"

// One registration per window API. A callback can outlive the renderer, or
// even trigger its destruction while calling the original window procedure.
template<class Fn>
class RendererHook
{
	const Fn target;
	Fn original = nullptr;
	std::mutex mutex;
	unsigned users = 0;
	unsigned calls = 0;
	bool disabled = false;

	// In particular, SetWindowLongA callers use GetLastError to distinguish
	// a zero previous value from a failed call.
	struct LastError {
		DWORD value = GetLastError();
		~LastError() { SetLastError(value); }
	};

	void RemoveIfIdle()
	{
		if (disabled && !calls && MH_RemoveHook(target) == MH_OK) {
			original = nullptr;
			disabled = false;
		}
	}

public:
	explicit RendererHook(Fn fn) : target(fn) {}

	bool Acquire(Fn callback)
	{
		std::lock_guard lock(mutex);
		if (users++) {
			return original != nullptr && !disabled;
		}
		if (!original) {
			LPVOID trampoline = nullptr;
			if (MH_CreateHook(target, callback, &trampoline) != MH_OK) {
				return false;
			}
			original = reinterpret_cast<Fn>(trampoline);
			disabled = true;
		}
		if (disabled && MH_EnableHook(target) != MH_OK) {
			RemoveIfIdle();
			return false;
		}
		disabled = false;
		return true;
	}

	void Release()
	{
		std::lock_guard lock(mutex);
		if (!users || --users || !original) {
			return;
		}
		const auto status = MH_DisableHook(target);
		if (status == MH_OK || status == MH_ERROR_DISABLED) {
			disabled = true;
			RemoveIfIdle();
		}
	}

	// Keep DllCanUnloadNow false during dispatch. Never hold the mutex while
	// calling user32, since window messages may re-enter the renderer.
	class Call : private LastError, private CBaseObject
	{
		RendererHook& hook;
		Fn fn;

	public:
		explicit Call(RendererHook& owner) : CBaseObject(NAME("Renderer hook")), hook(owner)
		{
			std::lock_guard lock(hook.mutex);
			++hook.calls;
			// A thread may have entered the detour just before it was disabled.
			fn = hook.original ? hook.original : hook.target;
			SetLastError(LastError::value);
		}
		Call(const Call&) = delete;
		~Call()
		{
			LastError::value = GetLastError();
			std::lock_guard lock(hook.mutex);
			--hook.calls;
			hook.RemoveIfIdle();
		}
		Fn Original() const { return fn; }
	};
};
