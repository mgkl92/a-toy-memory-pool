// Minimal test harness: no external dependency, one binary, exit code = failures.
#pragma once

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace testing {

struct TestCase {
  const char* name;
  void (*fn)();
};

inline TestCase* g_cases = nullptr;
inline int g_case_count = 0;
inline int g_case_capacity = 0;
// Atomic: CHECK may run on worker threads, and ThreadSanitizer rightly flags a
// plain int here.
inline std::atomic<int> g_checks{0};
inline std::atomic<int> g_failures{0};
inline const char* g_current = "";

inline void Register(const char* name, void (*fn)()) {
  if (g_case_count == g_case_capacity) {
    const int capacity = g_case_capacity == 0 ? 32 : g_case_capacity * 2;
    auto* grown = static_cast<TestCase*>(std::realloc(g_cases, sizeof(TestCase) * capacity));
    if (grown == nullptr) {
      std::fprintf(stderr, "out of memory registering tests\n");
      std::exit(2);
    }
    g_cases = grown;
    g_case_capacity = capacity;
  }
  g_cases[g_case_count++] = TestCase{name, fn};
}

inline void Fail(const char* file, int line, const char* expression) {
  ++g_failures;
  std::fprintf(stderr, "  FAIL [%s] %s:%d: %s\n", g_current, file, line, expression);
}

inline int RunAll() {
  std::printf("running %d test cases\n", g_case_count);
  for (int i = 0; i < g_case_count; ++i) {
    g_current = g_cases[i].name;
    const int before = g_failures.load(std::memory_order_relaxed);
    g_cases[i].fn();
    std::printf("  %-40s %s\n", g_cases[i].name,
                g_failures.load(std::memory_order_relaxed) == before ? "ok" : "FAILED");
    std::fflush(stdout);
  }
  std::printf("%d checks, %d failures\n", g_checks.load(std::memory_order_relaxed),
              g_failures.load(std::memory_order_relaxed));
  return g_failures.load(std::memory_order_relaxed) == 0 ? 0 : 1;
}

}  // namespace testing

#define TEST(name)                                                     \
  static void name();                                                  \
  static const bool g_registered_##name =                              \
      (::testing::Register(#name, &name), true);                       \
  static void name()

#define CHECK(expression)                                              \
  do {                                                                 \
    ++::testing::g_checks;                                             \
    if (!(expression)) {                                               \
      ::testing::Fail(__FILE__, __LINE__, #expression);                \
    }                                                                  \
  } while (0)

#define CHECK_EQ(actual, expected)                                     \
  do {                                                                 \
    ++::testing::g_checks;                                             \
    const auto check_actual = (actual);                                \
    const auto check_expected = (expected);                            \
    if (!(check_actual == check_expected)) {                           \
      std::fprintf(stderr, "  FAIL [%s] %s:%d: %s == %s (got %lld, want %lld)\n", \
                   ::testing::g_current, __FILE__, __LINE__, #actual,   \
                   #expected, static_cast<long long>(check_actual),    \
                   static_cast<long long>(check_expected));            \
      ++::testing::g_failures;                                         \
    }                                                                  \
  } while (0)
