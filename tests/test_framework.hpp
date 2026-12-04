#pragma once

#include <cstdio>
#include <string>

namespace gsb::mesh::test_support {

class TestContext {
public:
    explicit TestContext(const char* suite) : suite_(suite) {}

    void check(bool condition, const char* file, int line, const char* expression) {
        ++checks_;
        if (!condition) {
            ++failures_;
            std::fprintf(stderr, "[%s] FAIL %s:%d: %s\n", suite_, file, line,
                         expression);
        }
    }

    int failures() const noexcept { return failures_; }
    int checks() const noexcept { return checks_; }

    int finish() const {
        std::printf("[%s] %d checks, %d failures\n", suite_, checks_, failures_);
        return failures_ == 0 ? 0 : 1;
    }

private:
    const char* suite_;
    int checks_ = 0;
    int failures_ = 0;
};

} // namespace gsb::mesh::test_support

#define GSB_CHECK(context, condition) \
    (context).check((condition), __FILE__, __LINE__, #condition)

#define GSB_CHECK_EQ(context, actual, expected)                                          \
    do {                                                                                \
        const auto& gsb_actual = (actual);                                              \
        const auto& gsb_expected = (expected);                                          \
        if (!(gsb_actual == gsb_expected)) {                                           \
            (context).check(false, __FILE__, __LINE__,                                  \
                             #actual " == " #expected);                                 \
        } else {                                                                        \
            (context).check(true, __FILE__, __LINE__, #actual " == " #expected);        \
        }                                                                               \
    } while (0)
