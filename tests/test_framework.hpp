#pragma once

#include <exception>
#include <string>
#include <vector>

namespace hgtest {

struct TestCase {
    std::string name;
    void (*fn)() = nullptr;
};

inline std::vector<TestCase>& testRegistry() {
    static std::vector<TestCase> registry;
    return registry;
}

struct Registrar {
    Registrar(const char* name, void (*fn)()) {
        testRegistry().push_back(TestCase{name, fn});
    }
};

class TestFailure : public std::exception {
public:
    explicit TestFailure(std::string message) : message_(std::move(message)) {}
    const char* what() const noexcept override { return message_.c_str(); }

private:
    std::string message_;
};

inline void checkTrue(bool condition, const char* expression,
                      const char* file, int line) {
    if (!condition) {
        throw TestFailure(std::string("CHECK failed: ") + expression +
                          " at " + file + ":" + std::to_string(line));
    }
}

template <typename A, typename B>
void checkEqual(const A& actual, const B& expected, const char* expression,
                const char* file, int line) {
    if (!(actual == expected)) {
        throw TestFailure(std::string("CHECK_EQ failed: ") + expression +
                          " at " + file + ":" + std::to_string(line));
    }
}

template <typename A, typename B>
void checkNotEqual(const A& actual, const B& expected, const char* expression,
                   const char* file, int line) {
    if (actual == expected) {
        throw TestFailure(std::string("CHECK_NE failed: ") + expression +
                          " at " + file + ":" + std::to_string(line));
    }
}

}  // namespace hgtest

#define HG_CONCAT_IMPL(a, b) a##b
#define HG_CONCAT(a, b) HG_CONCAT_IMPL(a, b)

#define HG_TEST(name)                                                          \
    static void HG_CONCAT(hg_test_impl_, name)();                              \
    static ::hgtest::Registrar HG_CONCAT(hg_registrar_, name)(                 \
        #name, &HG_CONCAT(hg_test_impl_, name));                               \
    static void HG_CONCAT(hg_test_impl_, name)()

#define HG_CHECK(condition)                                                    \
    ::hgtest::checkTrue(static_cast<bool>(condition), #condition, __FILE__,    \
                        __LINE__)

#define HG_CHECK_EQ(actual, expected)                                          \
    ::hgtest::checkEqual((actual), (expected), #actual " == " #expected,       \
                         __FILE__, __LINE__)

#define HG_CHECK_NE(actual, expected)                                         \
    ::hgtest::checkNotEqual((actual), (expected),                             \
                            #actual " != " #expected, __FILE__, __LINE__)
