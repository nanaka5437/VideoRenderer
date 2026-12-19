/*
 * Minimal test harness for MpcVideoRendererTests (fork addition).
 *
 * TEST(name) registers a test. CHECK / CHECK_EQ record a failure and keep going,
 * REQUIRE stops the current test. main() runs every test and returns the number
 * of failed tests, so CI fails on any failure.
 */

#pragma once

#include <cstdio>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace tf {

struct TestCase {
	const char* name;
	void (*fn)();
};

std::vector<TestCase>& Registry();
void ReportFailure(const char* file, int line, const std::string& message);

struct Registrar {
	Registrar(const char* name, void (*fn)()) { Registry().push_back({ name, fn }); }
};

struct RequireFailed {};

// Runs fn with structured exception handling, so an access violation (a guard page hit)
// becomes a test failure with a message instead of a crash. Returns false on an exception.
bool RunGuarded(const std::function<void()>& fn, unsigned long* exceptionCode);

template <typename T>
std::string ToString(const T& v) { return std::to_string(v); }
inline std::string ToString(const std::string& v) { return v; }
inline std::string ToString(const char* v) { return v; }

} // namespace tf

#define TF_CONCAT2(a, b) a##b
#define TF_CONCAT(a, b) TF_CONCAT2(a, b)

#define TEST(name)                                                         \
	static void name();                                                    \
	static tf::Registrar TF_CONCAT(name, _registrar)(#name, &name);        \
	static void name()

#define CHECK(cond)                                                        \
	do {                                                                   \
		if (!(cond)) {                                                     \
			tf::ReportFailure(__FILE__, __LINE__, "CHECK(" #cond ")");     \
		}                                                                  \
	} while (0)

#define CHECK_EQ(actual, expected)                                         \
	do {                                                                   \
		const auto tf_a = (actual);                                        \
		const auto tf_e = (expected);                                      \
		if (!(tf_a == tf_e)) {                                             \
			tf::ReportFailure(__FILE__, __LINE__,                          \
				std::string("CHECK_EQ(" #actual ", " #expected ") : ")     \
				+ tf::ToString(tf_a) + " != " + tf::ToString(tf_e));       \
		}                                                                  \
	} while (0)

#define CHECK_MSG(cond, msg)                                               \
	do {                                                                   \
		if (!(cond)) {                                                     \
			tf::ReportFailure(__FILE__, __LINE__, (msg));                  \
		}                                                                  \
	} while (0)

#define REQUIRE(cond)                                                      \
	do {                                                                   \
		if (!(cond)) {                                                     \
			tf::ReportFailure(__FILE__, __LINE__, "REQUIRE(" #cond ")");   \
			throw tf::RequireFailed{};                                     \
		}                                                                  \
	} while (0)
