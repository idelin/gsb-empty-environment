#pragma once

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace evtxtest {

struct TestRegistry {
    using TestFn = void (*)();
    struct Case {
        const char* name;
        TestFn fn;
    };
    std::vector<Case>& cases() {
        static std::vector<Case> registry;
        return registry;
    }
    int failures = 0;
};

inline TestRegistry& registry() {
    static TestRegistry instance;
    return instance;
}

struct CheckFailure {
    std::string message;
};

inline void reportFailure(const char* expression, const char* file, int line) {
    std::fprintf(stderr, "  CHECK failed: %s (%s:%d)\n", expression, file, line);
    throw CheckFailure{std::string(expression)};
}

#define EVTX_CHECK(condition)                                                      \
    do {                                                                           \
        if (!(condition)) {                                                        \
            ::evtxtest::reportFailure(#condition, __FILE__, __LINE__);             \
        }                                                                          \
    } while (false)

#define EVTX_CHECK_EQ(actual, expected)                                            \
    do {                                                                           \
        auto actualValue = (actual);                                               \
        auto expectedValue = (expected);                                           \
        if (!(actualValue == expectedValue)) {                                     \
            std::fprintf(stderr,                                                  \
                         "  CHECK failed: %s == %s, got %lld vs %lld (%s:%d)\n",  \
                         #actual, #expected,                                       \
                         static_cast<long long>(actualValue),                      \
                         static_cast<long long>(expectedValue), __FILE__,          \
                         __LINE__);                                                \
            throw ::evtxtest::CheckFailure{#actual " == " #expected};             \
        }                                                                          \
    } while (false)

#define EVTX_TEST(name)                                                            \
    static void name();                                                            \
    namespace {                                                                    \
    struct name##Registrar {                                                       \
        name##Registrar() {                                                        \
            ::evtxtest::registry().cases().push_back({#name, &name});              \
        }                                                                          \
    };                                                                             \
    static name##Registrar name##RegistrarInstance;                                \
    }                                                                              \
    static void name()

}  // namespace evtxtest
