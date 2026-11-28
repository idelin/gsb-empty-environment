#ifndef SRV6_TEST_FRAMEWORK_HPP
#define SRV6_TEST_FRAMEWORK_HPP

#include <iostream>
#include <string>
#include <vector>

namespace tf {

struct TestCase {
    const char* name;
    void (*function)();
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
    Registrar(const char* name, void (*function)()) {
        registry().push_back(TestCase{name, function});
    }
};

inline void reportFailure(const char* expression, const char* file, int line) {
    std::cerr << "  CHECK failed: " << expression << " at " << file << ":" << line << "\n";
    ++failures();
}

}  // namespace tf

#define TEST(name)                                                       \
    static void test_##name();                                           \
    static ::tf::Registrar registrar_##name(#name, &test_##name);        \
    static void test_##name()

#define CHECK(expression)                                                \
    do {                                                                 \
        if (!(expression)) {                                             \
            ::tf::reportFailure(#expression, __FILE__, __LINE__);        \
        }                                                                \
    } while (0)

#define REQUIRE(expression)                                              \
    do {                                                                 \
        if (!(expression)) {                                             \
            ::tf::reportFailure(#expression, __FILE__, __LINE__);        \
            return;                                                      \
        }                                                                \
    } while (0)

#endif  // SRV6_TEST_FRAMEWORK_HPP
