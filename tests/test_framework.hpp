#pragma once

#include "nfcsec/nfcsec.hpp"

#include <cstdio>
#include <exception>
#include <string>
#include <vector>

// Minimal dependency-free unit test harness: NFC_TEST registers a case,
// NFC_CHECK records a boolean assertion without aborting the case, and
// NFC_CHECK_THROWS_CODE verifies the stable ErrorCode of a NfcSecError.
namespace nfctest {

struct TestCase {
    const char* name;
    void (*fn)();
};

inline std::vector<TestCase>& test_cases() {
    static std::vector<TestCase> cases;
    return cases;
}

struct Registrar {
    Registrar(const char* name, void (*fn)()) {
        test_cases().push_back(TestCase{name, fn});
    }
};

inline int& check_count() {
    static int count = 0;
    return count;
}

inline int& failure_count() {
    static int count = 0;
    return count;
}

inline void record_check(bool ok, const char* expression, const char* file,
                        int line) {
    ++check_count();
    if (!ok) {
        ++failure_count();
        std::printf("  CHECK FAILED [%s:%d]: %s\n", file, line, expression);
    }
}

inline void check_bytes_equal(const nfcsec::Bytes& actual,
                              const nfcsec::Bytes& expected,
                              const char* expression, const char* file,
                              int line) {
    ++check_count();
    if (actual == expected) return;
    ++failure_count();
    std::printf("  BYTES MISMATCH [%s:%d]: %s\n"
                "    actual  = %s\n"
                "    expected= %s\n",
                file, line, expression,
                nfcsec::bytes_to_hex(actual).c_str(),
                nfcsec::bytes_to_hex(expected).c_str());
}

inline int run_all() {
    int failed_cases = 0;
    for (const TestCase& test_case : test_cases()) {
        int failures_before = failure_count();
        std::printf("[ RUN  ] %s\n", test_case.name);
        try {
            test_case.fn();
        } catch (const nfcsec::NfcSecError& error) {
            ++failure_count();
            std::printf("  UNEXPECTED NfcSecError code=%s: %s\n",
                        nfcsec::error_code_name(error.code()), error.what());
            ++failed_cases;
            continue;
        } catch (const std::exception& error) {
            ++failure_count();
            std::printf("  UNEXPECTED exception: %s\n", error.what());
            ++failed_cases;
            continue;
        }
        if (failure_count() == failures_before) {
            std::printf("[  OK  ] %s\n", test_case.name);
        } else {
            std::printf("[ FAIL ] %s\n", test_case.name);
            ++failed_cases;
        }
    }
    std::printf("\n=== %zu test cases, %d checks, %d failed case(s), "
                "%d failed check(s) ===\n",
                test_cases().size(), check_count(), failed_cases,
                failure_count());
    return (failed_cases == 0 && failure_count() == 0) ? 0 : 1;
}

}  // namespace nfctest

#define NFC_TEST_CONCAT_INNER(a, b) a##b
#define NFC_TEST_CONCAT(a, b) NFC_TEST_CONCAT_INNER(a, b)

#define NFC_TEST(name)                                                         \
    static void name();                                                        \
    static ::nfctest::Registrar NFC_TEST_CONCAT(nfc_reg_, name)(#name, name);  \
    static void name()

#define NFC_CHECK(condition)                                                   \
    ::nfctest::record_check((condition) ? true : false, #condition,           \
                            __FILE__, __LINE__)

#define NFC_CHECK_EQ(actual, expected)                                         \
    do {                                                                       \
        auto nfc_actual_ = (actual);                                           \
        auto nfc_expected_ = (expected);                                       \
        ::nfctest::record_check(nfc_actual_ == nfc_expected_,                  \
                                #actual " == " #expected, __FILE__, __LINE__); \
    } while (0)

#define NFC_CHECK_BYTES(actual, expected)                                     \
    ::nfctest::check_bytes_equal((actual), (expected), #actual " == " #expected,\
                                 __FILE__, __LINE__)

#define NFC_CHECK_THROWS_CODE(expression, expected_code)                       \
    do {                                                                       \
        bool nfc_threw_ = false;                                               \
        ::nfcsec::ErrorCode nfc_code_ = ::nfcsec::ErrorCode::Ok;              \
        try {                                                                  \
            (void)(expression);                                                \
        } catch (const ::nfcsec::NfcSecError& error) {                         \
            nfc_threw_ = true;                                                 \
            nfc_code_ = error.code();                                          \
        }                                                                      \
        if (!nfc_threw_) {                                                     \
            ::nfctest::record_check(false,                                     \
                                    "expression throws " #expected_code        \
                                    " (no exception)", __FILE__, __LINE__);   \
        } else if (nfc_code_ != (expected_code)) {                             \
            ::nfctest::record_check(                                           \
                false, "expression throws " #expected_code                     \
                       " (got different code)", __FILE__, __LINE__);           \
            std::printf("         got error code: %s\n",                       \
                        ::nfcsec::error_code_name(nfc_code_));                 \
        } else {                                                               \
            ::nfctest::record_check(true,                                      \
                                    "expression throws " #expected_code,      \
                                    __FILE__, __LINE__);                      \
        }                                                                      \
    } while (0)
