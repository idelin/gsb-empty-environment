#ifndef GS2_TEST_FRAMEWORK_HPP
#define GS2_TEST_FRAMEWORK_HPP

#include <cstdio>
#include <string>
#include <vector>

#include "gs2/gs2_error.hpp"

namespace gs2test {

struct TestCase {
    const char* name;
    void (*fn)();
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> cases;
    return cases;
}

inline int& failures() {
    static int count = 0;
    return count;
}

struct Registrar {
    Registrar(const char* name, void (*fn)()) {
        registry().push_back(TestCase{name, fn});
    }
};

inline void fail(const char* expr, const char* file, int line) {
    std::fprintf(stderr, "  FAIL %s:%d: %s\n", file, line, expr);
    ++failures();
}

inline int runAll() {
    for (const TestCase& testCase : registry()) {
        const int before = failures();
        std::printf("[ RUN  ] %s\n", testCase.name);
        testCase.fn();
        if (failures() == before) {
            std::printf("[ PASS ] %s\n", testCase.name);
        } else {
            std::printf("[ FAIL ] %s\n", testCase.name);
        }
    }
    std::printf("%zu tests, %d failures\n", registry().size(), failures());
    return failures() == 0 ? 0 : 1;
}

}  // namespace gs2test

#define GS2_TEST(name)                                                    \
    static void name();                                                   \
    static ::gs2test::Registrar registrar_##name(#name, name);            \
    static void name()

#define CHECK(expr)                                                       \
    do {                                                                  \
        if (!(expr)) {                                                    \
            ::gs2test::fail(#expr, __FILE__, __LINE__);                   \
            return;                                                       \
        }                                                                 \
    } while (0)

#define CHECK_EQ(actual, expected)                                        \
    do {                                                                  \
        auto gs2Actual = (actual);                                        \
        auto gs2Expected = (expected);                                    \
        if (!(gs2Actual == gs2Expected)) {                                \
            ::gs2test::fail(#actual " == " #expected, __FILE__, __LINE__);\
            return;                                                       \
        }                                                                 \
    } while (0)

#define GS2_TEST_MAIN()                                                   \
    int main() { return ::gs2test::runAll(); }

#endif  // GS2_TEST_FRAMEWORK_HPP
