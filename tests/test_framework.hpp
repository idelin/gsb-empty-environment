#pragma once

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <vector>

namespace iopmp_test {

struct Case {
    std::string name;
    std::function<void()> fn;
};

inline std::vector<Case>& registry() {
    static std::vector<Case> cases;
    return cases;
}

struct Registrar {
    Registrar(const char* name, std::function<void()> fn) {
        registry().push_back(Case{name, std::move(fn)});
    }
};

struct AssertionError {
    std::string message;
};

inline void check(bool condition, const char* expression, const char* file,
                  int line) {
    if (!condition) {
        throw AssertionError{std::string(file) + ":" + std::to_string(line) +
                             "  assertion failed: " + expression};
    }
}

inline int runAll() {
    int failed = 0;
    for (const Case& test : registry()) {
        try {
            test.fn();
            std::printf("[ PASS ] %s\n", test.name.c_str());
        } catch (const AssertionError& error) {
            ++failed;
            std::printf("[ FAIL ] %s\n         %s\n", test.name.c_str(),
                        error.message.c_str());
        } catch (const std::exception& ex) {
            ++failed;
            std::printf("[ FAIL ] %s\n         unexpected exception: %s\n",
                        test.name.c_str(), ex.what());
        }
    }
    std::printf("\n%zu test(s), %d failed\n", registry().size(), failed);
    return failed == 0 ? 0 : 1;
}

}  // namespace iopmp_test

#define TEST_CASE(name)                                                    \
    static void name##_body();                                             \
    static ::iopmp_test::Registrar name##_registrar(#name, name##_body);   \
    static void name##_body()

#define REQUIRE(expr) ::iopmp_test::check((expr), #expr, __FILE__, __LINE__)
