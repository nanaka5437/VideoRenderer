#include "stdafx.h"
#include <thread>
#include "RendererWindowHooks.h"
#include "TestFramework.h"

namespace {
	volatile int multiplier = 3;
	__declspec(noinline) int WINAPI LocalTarget(int value)
	{
		SetLastError(ERROR_INVALID_HANDLE);
		return value * multiplier + 1;
	}

	RendererHook hook(&LocalTarget);
	auto volatile invokeTarget = &LocalTarget;
	HANDLE entered = nullptr;
	HANDLE resumeCall = nullptr;

	int WINAPI OnCall(int value)
	{
		decltype(hook)::Call call(hook);
		if (entered) {
			SetEvent(entered);
			if (WaitForSingleObject(resumeCall, 5000) != WAIT_OBJECT_0) {
				return -1;
			}
		} else {
			// A window message may destroy the last renderer on this thread.
			hook.Release();
		}
		return call.Original()(value) + 100;
	}
}

TEST(RendererHook_release_during_dispatch)
{
	REQUIRE(MH_Initialize() == MH_OK);
	struct Cleanup {
		~Cleanup() {
			if (entered) CloseHandle(entered);
			if (resumeCall) CloseHandle(resumeCall);
			entered = resumeCall = nullptr;
			MH_Uninitialize();
		}
	} cleanup;

	REQUIRE(hook.Acquire(OnCall));
	CHECK(invokeTarget(5) == 116);
	CHECK(GetLastError() == ERROR_INVALID_HANDLE);
	CHECK(invokeTarget(5) == 16);

	entered = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	resumeCall = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	REQUIRE(entered && resumeCall);
	REQUIRE(hook.Acquire(OnCall));
	REQUIRE(hook.Acquire(OnCall));
	hook.Release();
	int result = 0;
	DWORD error = 0;
	std::thread worker([&] {
		result = invokeTarget(5);
		error = GetLastError();
	});
	CHECK(WaitForSingleObject(entered, 5000) == WAIT_OBJECT_0);
	hook.Release();
	CHECK(invokeTarget(5) == 16);
	SetEvent(resumeCall);
	worker.join();
	CHECK(result == 116);
	CHECK(error == ERROR_INVALID_HANDLE);
	CHECK(MH_RemoveHook(LocalTarget) == MH_ERROR_NOT_CREATED);
}

TEST(RendererWindowHooks_overlapping_initialization)
{
	using namespace RendererWindowHooks;
	const HANDLE started = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	const HANDLE proceed = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	REQUIRE(started && proceed);

	bool during = false, after = true;
	std::thread other([&] {
		{
			ScopedInitVPThread scope;
			SetEvent(started);
			WaitForSingleObject(proceed, 5000);
			during = IsInitVPThread();
		}
		after = IsInitVPThread();
	});
	CHECK(WaitForSingleObject(started, 5000) == WAIT_OBJECT_0);
	CHECK(!IsInitVPThread());
	{
		ScopedInitVPThread scope;
		CHECK(IsInitVPThread());
		// the other renderer finishes first
		SetEvent(proceed);
		other.join();
		CHECK(during && !after);
		CHECK(IsInitVPThread());
		{
			// a reset that has to create the device again
			ScopedInitVPThread nested;
			nested.Release();
			CHECK(IsInitVPThread());
		}
		CHECK(IsInitVPThread());
		scope.Release();
		CHECK(!IsInitVPThread());
	}
	CHECK(!IsInitVPThread());
	CloseHandle(started);
	CloseHandle(proceed);
}
