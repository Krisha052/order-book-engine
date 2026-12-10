#pragma once

// Minimal self-registering test harness, same style as tests/test_main.cpp.
// Usage: TEST(name) { CHECK(...); }  and call run_tests(argc, argv) from main.
// An optional argument filters tests by substring.

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <vector>

namespace harness {

struct TestCase {
  const char* name;
  std::function<void()> fn;
};
inline std::vector<TestCase>& registry() {
  static std::vector<TestCase> r;
  return r;
}
struct Register {
  Register(const char* n, std::function<void()> f) { registry().push_back({n, std::move(f)}); }
};
inline int g_failures = 0;

inline int run_tests(int argc, char** argv) {
  const char* filter = argc > 1 ? argv[1] : nullptr;
  int failed = 0, ran = 0;
  for (const TestCase& t : registry()) {
    if (filter && !std::strstr(t.name, filter)) continue;
    ++ran;
    const int before = g_failures;
    t.fn();
    const bool ok = g_failures == before;
    if (!ok) ++failed;
    std::printf("[%s] %s\n", ok ? " OK " : "FAIL", t.name);
  }
  std::printf("\n%d tests, %d failed\n", ran, failed);
  return failed == 0 && ran > 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}

}  // namespace harness

#define TEST(name)                                       \
  static void name();                                    \
  static harness::Register reg_##name(#name, name);      \
  static void name()

#define CHECK(cond)                                                              \
  do {                                                                           \
    if (!(cond)) {                                                               \
      std::fprintf(stderr, "  FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
      ++harness::g_failures;                                                     \
      return;                                                                    \
    }                                                                            \
  } while (0)

#define CHECK_EQ(a, b) CHECK((a) == (b))
