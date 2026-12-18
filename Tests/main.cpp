/*
 * Test runner for MpcVideoRendererTests (fork addition).
 *
 * Usage: MpcVideoRendererTests.exe [--filter <path to MpcVideoRenderer(64).ax>] [name substring]
 * Without --filter, the renderer is looked up in ..\Filter_x64 (or ..\Filter_x86) next to the exe.
 */

#include <windows.h>
#include <cstring>
#include <string>
#include "TestFramework.h"
#include "TestEnv.h"

namespace tf {

std::vector<TestCase>& Registry()
{
	static std::vector<TestCase> tests;
	return tests;
}

static int g_failuresInTest = 0;

void ReportFailure(const char* file, int line, const std::string& message)
{
	const char* name = strrchr(file, '\\');
	std::printf("    FAIL %s:%d: %s\n", name ? name + 1 : file, line, message.c_str());
	++g_failuresInTest;
}

static int SehFilter(unsigned long code)
{
	// Let C++ exceptions (RequireFailed, std::exception) reach the runner's try/catch.
	return code == 0xE06D7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER;
}

bool RunGuarded(const std::function<void()>& fn, unsigned long* exceptionCode)
{
	__try {
		fn();
		return true;
	}
	__except (SehFilter(*exceptionCode = GetExceptionCode())) {
		return false;
	}
}

} // namespace tf

namespace testenv {

std::wstring g_filterPath;

const std::wstring& FilterPath() { return g_filterPath; }

static std::wstring DefaultFilterPath()
{
	wchar_t exe[MAX_PATH] = {};
	GetModuleFileNameW(nullptr, exe, MAX_PATH);
	std::wstring dir(exe);
	dir.resize(dir.find_last_of(L'\\'));                 // ...\_bin\Tests_x64
	dir.resize(dir.find_last_of(L'\\'));                 // ...\_bin
#ifdef _WIN64
	return dir + L"\\Filter_x64\\MpcVideoRenderer64.ax";
#else
	return dir + L"\\Filter_x86\\MpcVideoRenderer.ax";
#endif
}

} // namespace testenv

int wmain(int argc, wchar_t* argv[])
{
	std::wstring nameFilter;
	for (int i = 1; i < argc; i++) {
		if (wcscmp(argv[i], L"--filter") == 0 && i + 1 < argc) {
			testenv::g_filterPath = argv[++i];
		} else {
			nameFilter = argv[i];
		}
	}
	if (testenv::g_filterPath.empty()) {
		testenv::g_filterPath = testenv::DefaultFilterPath();
	}

	int failedTests = 0;
	int ranTests = 0;

	for (const auto& test : tf::Registry()) {
		const std::string name(test.name);
		if (!nameFilter.empty() && std::wstring(name.begin(), name.end()).find(nameFilter) == std::wstring::npos) {
			continue;
		}
		++ranTests;
		tf::g_failuresInTest = 0;
		std::printf("[ RUN  ] %s\n", test.name);
		std::fflush(stdout);

		try {
			test.fn();
		}
		catch (const tf::RequireFailed&) {
			// already reported
		}
		catch (const std::exception& e) {
			tf::ReportFailure(__FILE__, __LINE__, std::string("unexpected exception: ") + e.what());
		}

		if (tf::g_failuresInTest) {
			++failedTests;
			std::printf("[ FAIL ] %s\n", test.name);
		} else {
			std::printf("[  OK  ] %s\n", test.name);
		}
		std::fflush(stdout);
	}

	std::printf("\n%d test(s) run, %d failed\n", ranTests, failedTests);
	return failedTests;
}
