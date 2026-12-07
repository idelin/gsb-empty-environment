#pragma once

#include "bissca/common.hpp"

#include <cmath>
#include <cstdio>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

namespace bissca_test {

struct TestCase {
    std::string name;
    std::function<void()> fn;
};

std::vector<TestCase>& registry();
void registerCase(const char* name, std::function<void()> fn);
int runAll();

class TestFailure : public std::exception {
public:
    explicit TestFailure(std::string message) : message_(std::move(message)) {}
    const char* what() const noexcept override { return message_.c_str(); }

private:
    std::string message_;
};

inline std::string bytesPreview(const bissca::Bytes& b) {
    return "bytes(" + std::to_string(b.size()) + "):" + bissca::toHex(b);
}

} // namespace bissca_test

#define BISS_TEST_CAT_IMPL(a, b) a##b
#define BISS_TEST_CAT(a, b) BISS_TEST_CAT_IMPL(a, b)

// Define a test case registered with the global runner.
#define TEST_CASE(name)                                                                      \
    static void BISS_TEST_CAT(biss_test_fn_, __LINE__)();                                   \
    static ::bissca_test::Registrar BISS_TEST_CAT(biss_test_reg_, __LINE__)(                 \
        name, &BISS_TEST_CAT(biss_test_fn_, __LINE__));                                      \
    static void BISS_TEST_CAT(biss_test_fn_, __LINE__)()

namespace bissca_test {
struct Registrar {
    Registrar(const char* name, void (*fn)()) {
        registerCase(name, [fn]() { fn(); });
    }
    Registrar(const char* name, std::function<void()> fn) {
        registerCase(name, std::move(fn));
    }
};
} // namespace bissca_test

#define BISS_FAIL(msg) throw ::bissca_test::TestFailure(std::string(__FILE__) + ":" +        \
                                                        std::to_string(__LINE__) + ": " + msg)

#define CHECK(cond)                                                                          \
    do {                                                                                     \
        if (!(cond)) BISS_FAIL(std::string("CHECK failed: ") + #cond);                       \
    } while (0)

#define CHECK_TRUE(cond) CHECK(cond)
#define CHECK_FALSE(cond) CHECK(!(cond))

#define CHECK_EQ(a, b)                                                                       \
    do {                                                                                     \
        auto biss_v_a_ = (a);                                                                \
        auto biss_v_b_ = (b);                                                                \
        if (!(biss_v_a_ == biss_v_b_)) {                                                     \
            std::ostringstream biss_os_;                                                     \
            biss_os_ << "CHECK_EQ failed: " #a " == " #b " (" << biss_v_a_ << " vs "        \
                     << biss_v_b_ << ")";                                                    \
            BISS_FAIL(biss_os_.str());                                                       \
        }                                                                                    \
    } while (0)

#define CHECK_NE(a, b)                                                                       \
    do {                                                                                     \
        auto biss_v_a_ = (a);                                                                \
        auto biss_v_b_ = (b);                                                                \
        if (biss_v_a_ == biss_v_b_) {                                                        \
            std::ostringstream biss_os_;                                                     \
            biss_os_ << "CHECK_NE failed: " #a " != " #b;                                    \
            BISS_FAIL(biss_os_.str());                                                       \
        }                                                                                    \
    } while (0)

#define CHECK_BYTES_EQ(a, b)                                                                 \
    do {                                                                                     \
        const bissca::Bytes& biss_ba_ = (a);                                                 \
        const bissca::Bytes& biss_bb_ = (b);                                                 \
        if (!bissca::constantTimeEqual(biss_ba_, biss_bb_)) {                               \
            BISS_FAIL(std::string("CHECK_BYTES_EQ failed: ") + #a " = " +                    \
                      bissca::toHex(biss_ba_) + " ; " #b " = " + bissca::toHex(biss_bb_));   \
        }                                                                                    \
    } while (0)

#define CHECK_HEX_EQ(bytes, hex)                                                             \
    do {                                                                                     \
        bissca::Bytes biss_expected_ = bissca::fromHex(hex);                                 \
        CHECK_BYTES_EQ((bytes), biss_expected_);                                              \
    } while (0)

// Expect a BissCaError with a specific ErrorCode.
#define CHECK_THROWS_CODE(expr, expectedCode)                                                \
    do {                                                                                     \
        bool biss_caught_ = false;                                                           \
        bissca::ErrorCode biss_code_ = bissca::ErrorCode::Ok;                                \
        try {                                                                                \
            (void)(expr);                                                                    \
        } catch (const bissca::BissCaError& biss_err_) {                                      \
            biss_caught_ = true;                                                             \
            biss_code_ = biss_err_.code();                                                   \
        }                                                                                    \
        if (!biss_caught_) {                                                                 \
            BISS_FAIL(std::string("expected BissCaError(" #expectedCode ") from " #expr));   \
        }                                                                                    \
        if (biss_code_ != expectedCode) {                                                    \
            BISS_FAIL(std::string("expected error ") + #expectedCode + " but got " +        \
                      bissca::errorCodeName(biss_code_));                                    \
        }                                                                                    \
    } while (0)

#define CHECK_THROWS_ANY(expr)                                                               \
    do {                                                                                     \
        bool biss_caught_ = false;                                                           \
        try {                                                                                \
            (void)(expr);                                                                    \
        } catch (const std::exception&) {                                                    \
            biss_caught_ = true;                                                             \
        }                                                                                    \
        if (!biss_caught_) BISS_FAIL(std::string("expected exception from ") + #expr);      \
    } while (0)

#define INFO(...)                                                                            \
    do {                                                                                     \
        std::printf("  info: ");                                                            \
        std::printf(__VA_ARGS__);                                                            \
        std::printf("\n");                                                                   \
    } while (0)
