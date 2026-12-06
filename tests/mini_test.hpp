#pragma once

#include <cstdio>
#include <exception>
#include <functional>
#include <string>
#include <vector>

namespace minitest {

struct TestCase {
    std::string name;
    std::function<void()> fn;
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> cases;
    return cases;
}

struct Registrar {
    Registrar(const char* name, void (*fn)()) {
        registry().push_back(TestCase{name, std::function<void()>(fn)});
    }
};

struct Failure : std::exception {
    explicit Failure(std::string message) : message_(std::move(message)) {}
    const char* what() const noexcept override { return message_.c_str(); }
    std::string message_;
};

inline void fail(const std::string& message) { throw Failure(message); }

inline int run_all() {
    int passed = 0;
    int failed = 0;
    for (const TestCase& test : registry()) {
        try {
            test.fn();
            std::printf("[ PASS ] %s\n", test.name.c_str());
            ++passed;
        } catch (const Failure& failure) {
            std::printf("[ FAIL ] %s -- %s\n", test.name.c_str(),
                        failure.what());
            ++failed;
        } catch (const std::exception& ex) {
            std::printf("[ FAIL ] %s -- std::exception: %s\n",
                        test.name.c_str(), ex.what());
            ++failed;
        } catch (...) {
            std::printf("[ FAIL ] %s -- unknown exception\n", test.name.c_str());
            ++failed;
        }
    }
    std::printf("\n==== %d passed, %d failed, %zu total ====\n", passed,
                failed, registry().size());
    return failed == 0 ? 0 : 1;
}

}  // namespace minitest

#define MT_PASTE2(a, b) a##b
#define MT_PASTE(a, b) MT_PASTE2(a, b)

#define TEST_CASE(name)                                                       \
    static void MT_PASTE(mt_test_fn_, __LINE__)();                            \
    static minitest::Registrar MT_PASTE(mt_reg_, __LINE__)(                  \
        #name, &MT_PASTE(mt_test_fn_, __LINE__));                             \
    static void MT_PASTE(mt_test_fn_, __LINE__)()

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            minitest::fail(std::string("CHECK failed: ") + #cond + " (" +      \
                           __FILE__ + ":" + std::to_string(__LINE__) + ")");    \
        }                                                                      \
    } while (0)

#define CHECK_EQ(actual, expected)                                             \
    do {                                                                       \
        auto mt_actual_ = (actual);                                            \
        auto mt_expected_ = (expected);                                         \
        if (!(mt_actual_ == mt_expected_)) {                                   \
            minitest::fail(std::string("CHECK_EQ failed: ") + #actual +       \
                            " == " + #expected + " (" + __FILE__ + ":" +       \
                            std::to_string(__LINE__) + ")");                   \
        }                                                                      \
    } while (0)

#define CHECK_NE(actual, expected)                                            \
    do {                                                                       \
        auto mt_actual_ = (actual);                                            \
        auto mt_expected_ = (expected);                                         \
        if (mt_actual_ == mt_expected_) {                                      \
            minitest::fail(std::string("CHECK_NE failed: ") + #actual +       \
                            " != " + #expected + " (" + __FILE__ + ":" +       \
                            std::to_string(__LINE__) + ")");                   \
        }                                                                      \
    } while (0)
