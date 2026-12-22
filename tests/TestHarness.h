#pragma once

// Dependency-free test runner. TEST(name) registers a test; CHECK* record failures.
// Run all: ./cantor_tests   Run matching: ./cantor_tests <substring>

#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace cantor_test
{
/** Built with a sanitizer: everything runs several times slower, so speed limits do not apply. */
#if defined (__has_feature)
 #if __has_feature (address_sanitizer) || __has_feature (thread_sanitizer)
inline constexpr bool sanitized = true;
 #else
inline constexpr bool sanitized = false;
 #endif
#else
inline constexpr bool sanitized = false;
#endif

struct Case { const char* name; std::function<void()> fn; };

inline std::vector<Case>& registry() { static std::vector<Case> r; return r; }
inline int& failures() { static int f = 0; return f; }

struct Registrar { Registrar (const char* n, std::function<void()> f) { registry().push_back ({ n, std::move (f) }); } };

inline void fail (const char* file, int line, const std::string& msg)
{
    std::printf ("    FAIL %s:%d: %s\n", file, line, msg.c_str());
    ++failures();
}
} // namespace cantor_test

#define CT_CAT2(a, b) a##b
#define CT_CAT(a, b) CT_CAT2 (a, b)
#define TEST(name)                                                                              \
    static void CT_CAT (test_fn_, __LINE__)();                                                  \
    static cantor_test::Registrar CT_CAT (test_reg_, __LINE__) (name, CT_CAT (test_fn_, __LINE__)); \
    static void CT_CAT (test_fn_, __LINE__)()

#define CHECK(cond) \
    do { if (! (cond)) cantor_test::fail (__FILE__, __LINE__, #cond); } while (0)

#define CHECK_MSG(cond, ...)                                              \
    do { if (! (cond)) { char buf_[512]; std::snprintf (buf_, sizeof buf_, __VA_ARGS__); \
         cantor_test::fail (__FILE__, __LINE__, std::string (#cond) + "  [" + buf_ + "]"); } } while (0)
