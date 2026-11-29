#pragma once

#include <cstdio>
#include <cstdlib>
#include <exception>
#include <functional>
#include <string>
#include <vector>

namespace cmaf_test {

struct AssertionFailure : std::exception {
    explicit AssertionFailure(std::string msg) : message(std::move(msg)) {}
    const char* what() const noexcept override { return message.c_str(); }
    std::string message;
};

inline std::vector<std::function<void()>>& registry() {
    static std::vector<std::function<void()>> tests;
    return tests;
}

struct Registration {
    Registration(const char* name, std::function<void()> fn) {
        registry().push_back([name, fn = std::move(fn)]() {
            std::printf("[ RUN      ] %s\n", name);
            fn();
            std::printf("[       OK ] %s\n", name);
        });
    }
};

inline int run_all() {
    int failures = 0;
    for (const auto& test : registry()) {
        try {
            test();
        } catch (const AssertionFailure& ex) {
            std::printf("[  FAILED  ] %s\n", ex.what());
            ++failures;
        } catch (const std::exception& ex) {
            std::printf("[  FAILED  ] unexpected exception: %s\n", ex.what());
            ++failures;
        }
    }
    std::printf("%zu tests, %d failure(s)\n", registry().size(), failures);
    return failures == 0 ? 0 : 1;
}

#define CMAF_TEST(name)                                                          \
    static void name();                                                          \
    static cmaf_test::Registration reg_##name(#name, name);                      \
    static void name()

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            throw cmaf_test::AssertionFailure(std::string("CHECK failed: ") +    \
                                              #cond + " at " + __FILE__ + ":" +  \
                                              std::to_string(__LINE__));         \
        }                                                                        \
    } while (0)

#define CHECK_EQ(a, b)                                                           \
    do {                                                                         \
        auto ca = (a);                                                           \
        auto cb = (b);                                                           \
        if (!(ca == cb)) {                                                       \
            throw cmaf_test::AssertionFailure(std::string("CHECK_EQ failed: ") + \
                                              #a " == " #b " at " + __FILE__ +   \
                                              ":" + std::to_string(__LINE__));   \
        }                                                                        \
    } while (0)

}  // namespace cmaf_test
