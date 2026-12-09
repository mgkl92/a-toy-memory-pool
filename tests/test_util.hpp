// Minimal test harness: no external dependency, one binary, exit code = failures.
#pragma once

#include <atomic>
#include <cstdio>
#include <cstdlib>

namespace testing {

struct TestCase {
    const char* name;
    void (*fn)();
};

inline TestCase*& cases() {
    static TestCase* value = nullptr;
    return value;
}

inline int& case_count() {
    static int value = 0;
    return value;
}

inline int& case_capacity() {
    static int value = 0;
    return value;
}

inline std::atomic<int>& checks() {
    static std::atomic<int> value(0);
    return value;
}

inline std::atomic<int>& failures() {
    static std::atomic<int> value(0);
    return value;
}

inline const char*& current() {
    static const char* value = "";
    return value;
}

inline void Register(const char* name, void (*fn)()) {
    if (case_count() == case_capacity()) {
        const int capacity = case_capacity() == 0 ? 32 : case_capacity() * 2;
        auto* grown = static_cast<TestCase*>(std::realloc(cases(), sizeof(TestCase) * capacity));
        if (grown == nullptr) {
            std::fprintf(stderr, "out of memory registering tests\n");
            std::exit(2);
        }
        cases() = grown;
        case_capacity() = capacity;
    }
    cases()[case_count()++] = TestCase{name, fn};
}

inline void Fail(const char* file, int line, const char* expression) {
    ++failures();
    std::fprintf(stderr, "  FAIL [%s] %s:%d: %s\n", current(), file, line, expression);
}

inline int RunAll() {
    std::printf("running %d test cases\n", case_count());
    for (int i = 0; i < case_count(); ++i) {
        current() = cases()[i].name;
        const int before = failures().load(std::memory_order_relaxed);
        cases()[i].fn();
        std::printf("  %-48s %s\n", cases()[i].name,
                    failures().load(std::memory_order_relaxed) == before ? "ok" : "FAILED");
        std::fflush(stdout);
    }
    std::printf("%d checks, %d failures\n", checks().load(std::memory_order_relaxed),
                failures().load(std::memory_order_relaxed));
    return failures().load(std::memory_order_relaxed) == 0 ? 0 : 1;
}

} // namespace testing

#define TEST(name)                                                     \
    static void name();                                                \
    static const bool g_registered_##name =                            \
        (::testing::Register(#name, &name), true);                     \
    static void name()

#define CHECK(expression)                                              \
    do {                                                               \
        ++::testing::checks();                                         \
        if (!(expression)) {                                           \
            ::testing::Fail(__FILE__, __LINE__, #expression);          \
        }                                                              \
    } while (0)

#define CHECK_EQ(actual, expected)                                     \
    do {                                                               \
        ++::testing::checks();                                         \
        const long long check_actual = (actual);                       \
        const long long check_expected = (expected);                   \
        if (!(check_actual == check_expected)) {                       \
            std::fprintf(stderr, "  FAIL [%s] %s:%d: %s == %s (got %lld, want %lld)\n", \
                         ::testing::current(), __FILE__, __LINE__, #actual, \
                         #expected, check_actual, check_expected);     \
            ++::testing::failures();                                   \
        }                                                              \
    } while (0)
