#ifndef MPGRE_TEST_FRAMEWORK_HPP
#define MPGRE_TEST_FRAMEWORK_HPP

#include <cstdio>
#include <exception>
#include <functional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

// Minimal dependency-free unit test registry. Each MPGRE_TEST(name) defines a
// static registrar; main() calls mpgre_test::runAllTests().
namespace mpgre_test {

class TestFailure : public std::exception {
public:
    TestFailure(std::string file, int line, std::string message)
        : message_(std::move(message)) {
        std::ostringstream stream;
        stream << file << ':' << line << ' ' << message_;
        text_ = stream.str();
    }

    const char* what() const noexcept override { return text_.c_str(); }

private:
    std::string message_;
    std::string text_;
};

struct TestCase {
    std::string name;
    std::function<void()> function;
};

inline std::vector<TestCase>& testRegistry() {
    static std::vector<TestCase> registry;
    return registry;
}

struct TestRegistrar {
    TestRegistrar(const char* name, std::function<void()> function) {
        testRegistry().push_back(TestCase{name, std::move(function)});
    }
};

inline int runAllTests() {
    int passed = 0;
    int failed = 0;
    for (const TestCase& test : testRegistry()) {
        try {
            test.function();
            std::printf("[PASS] %s\n", test.name.c_str());
            ++passed;
        } catch (const TestFailure& failure) {
            std::printf("[FAIL] %s\n        %s\n", test.name.c_str(),
                        failure.what());
            ++failed;
        } catch (const std::exception& exception) {
            std::printf("[FAIL] %s\n        unexpected exception: %s\n",
                        test.name.c_str(), exception.what());
            ++failed;
        }
    }
    std::printf("\n%d passed, %d failed, %zu total\n", passed, failed,
                testRegistry().size());
    return failed == 0 ? 0 : 1;
}

} // namespace mpgre_test

#define MPGRE_TEST_PASTE_(a, b) a##b
#define MPGRE_TEST_PASTE(a, b) MPGRE_TEST_PASTE_(a, b)

#define MPGRE_TEST(name)                                                                      \
    static void MPGRE_TEST_PASTE(mpgre_test_impl_, name)();                                    \
    static ::mpgre_test::TestRegistrar MPGRE_TEST_PASTE(mpgre_test_reg_, name)(               \
        #name, &MPGRE_TEST_PASTE(mpgre_test_impl_, name));                                     \
    static void MPGRE_TEST_PASTE(mpgre_test_impl_, name)()

#define MPGRE_CHECK(condition)                                                                 \
    do {                                                                                       \
        if (!(condition)) {                                                                    \
            throw ::mpgre_test::TestFailure(__FILE__, __LINE__,                                \
                                            std::string("check failed: ") + #condition);       \
        }                                                                                      \
    } while (0)

#define MPGRE_CHECK_EQ(actual, expected)                                                       \
    do {                                                                                       \
        const auto mpgre_check_actual_ = (actual);                                              \
        const auto mpgre_check_expected_ = (expected);                                        \
        if (!(mpgre_check_actual_ == mpgre_check_expected_)) {                                \
            std::ostringstream mpgre_check_stream_;                                            \
            mpgre_check_stream_ << "expected " #actual " == " #expected " ("                   \
                                << mpgre_check_actual_ << " vs "                               \
                                << mpgre_check_expected_ << ")";                               \
            throw ::mpgre_test::TestFailure(__FILE__, __LINE__,                               \
                                            mpgre_check_stream_.str());                         \
        }                                                                                      \
    } while (0)

// Requires a VerificationResult to carry the expected VerifyError and prints
// the actual code plus the parser message on mismatch.
#define MPGRE_CHECK_ERROR(result, expected)                                                     \
    do {                                                                                       \
        const ::mpgre::VerificationResult& mpgre_check_result_ = (result);                     \
        if (mpgre_check_result_.error != (expected)) {                                         \
            std::ostringstream mpgre_check_stream_;                                            \
            mpgre_check_stream_ << "expected error "                                          \
                                << ::mpgre::errorString(expected) << " but got "               \
                                << ::mpgre::errorString(mpgre_check_result_.error) << " ["      \
                                << mpgre_check_result_.message << "]";                          \
            throw ::mpgre_test::TestFailure(__FILE__, __LINE__,                               \
                                            mpgre_check_stream_.str());                         \
        }                                                                                      \
    } while (0)

#endif // MPGRE_TEST_FRAMEWORK_HPP
