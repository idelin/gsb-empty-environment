#pragma once

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace test_framework {

struct TestCase {
    const char* name;
    void (*function)();
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> cases;
    return cases;
}

struct Registrar {
    Registrar(const char* name, void (*function)()) {
        registry().push_back(TestCase{name, function});
    }
};

struct Failure {
    std::string message;
};

inline int run_all() {
    int failed = 0;
    for (const TestCase& test_case : registry()) {
        try {
            test_case.function();
            std::printf("[ PASS ] %s\n", test_case.name);
        } catch (const Failure& failure) {
            ++failed;
            std::printf("[ FAIL ] %s: %s\n",
                        test_case.name, failure.message.c_str());
        } catch (const std::exception& exception) {
            ++failed;
            std::printf("[ FAIL ] %s: unexpected exception %s\n",
                        test_case.name, exception.what());
        } catch (...) {
            ++failed;
            std::printf("[ FAIL ] %s: unknown exception\n", test_case.name);
        }
    }
    std::printf("\n%zu test(s), %d failure(s)\n",
                static_cast<std::size_t>(registry().size()), failed);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}

}  // namespace test_framework

#define TEST_CASE(NAME)                                                     \
    static void NAME();                                                     \
    static ::test_framework::Registrar registrar_##NAME(#NAME, NAME);       \
    static void NAME()

#define CHECK_TRUE(EXPR)                                                    \
    do {                                                                    \
        if (!(EXPR)) {                                                      \
            throw ::test_framework::Failure{                                \
                std::string("CHECK_TRUE failed: ") + #EXPR +                \
                " (" + __FILE__ + ":" +                                     \
                std::to_string(__LINE__) + ")"};                            \
        }                                                                   \
    } while (false)

#define CHECK_FALSE(EXPR) CHECK_TRUE(!(EXPR))

#define CHECK_EQ(LEFT, RIGHT)                                               \
    do {                                                                    \
        auto check_left = (LEFT);                                           \
        auto check_right = (RIGHT);                                         \
        if (!(check_left == check_right)) {                                 \
            throw ::test_framework::Failure{                                \
                std::string("CHECK_EQ failed: ") + #LEFT + " == " +        \
                #RIGHT + " (" + __FILE__ + ":" +                            \
                std::to_string(__LINE__) + ")"};                            \
        }                                                                   \
    } while (false)

#define CHECK_STATUS(ACTUAL, EXPECTED)                                      \
    CHECK_EQ(static_cast<int>(ACTUAL), static_cast<int>(EXPECTED))
