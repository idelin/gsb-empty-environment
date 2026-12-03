// Minimal self-contained unit test framework and frame builders.
// No external test dependency (the component itself is zero-dependency too).
#pragma once

#include "lorawan11/lorawan11.hpp"

#include <cstdio>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace ltest {

struct TestCase {
    const char* name;
    std::function<void()> fn;
};

std::vector<TestCase>& registry();
int& failureCount();
int& checkCount();

struct Registrar {
    Registrar(const char* name, std::function<void()> fn);
};

int runAll();

std::vector<uint8_t> fromHex(const std::string& text);
std::string toHex(const uint8_t* data, std::size_t n);
std::string toHex(const std::vector<uint8_t>& bytes);

void appendLe16(std::vector<uint8_t>& out, uint16_t value);
void appendLe32(std::vector<uint8_t>& out, uint32_t value);

// Build FCtrl byte with the given flags and FOpts length.
uint8_t makeFCtrl(bool downlink, bool ack, bool adrAckReq, bool adr,
                  uint8_t foptsLen);

// Build MHDR | FHDR | tail (FPort + FRMPayload) for a data frame.
// `tail` is the bytes after FHDR (typically [FPort, FRMPayload...]).
std::vector<uint8_t> buildDataMessage(lorawan11::MType mtype,
                                     uint32_t devAddr, uint8_t fctrl,
                                     uint16_t fcnt16,
                                     const std::vector<uint8_t>& fopts,
                                     const std::vector<uint8_t>& tail);

// Append a 4-byte MIC to a message buffer.
std::vector<uint8_t> withMic(std::vector<uint8_t> message,
                             const lorawan11::Mic4& mic);

lorawan11::Mic4 micFromHex(const std::string& hex);
lorawan11::Key128 keyFromHex(const std::string& hex);
lorawan11::Eui64 euiFromHex(const std::string& hex);

}  // namespace ltest

#define LTEST_CAT_(a, b) a##b
#define LTEST_CAT(a, b) LTEST_CAT_(a, b)

#define TEST_CASE(name)                                                            \
    static void LTEST_CAT(ltest_body_, __LINE__)();                                 \
    static ::ltest::Registrar LTEST_CAT(ltest_reg_, __LINE__)(                     \
        name, &LTEST_CAT(ltest_body_, __LINE__));                                  \
    static void LTEST_CAT(ltest_body_, __LINE__)()

#define CHECK(cond)                                                                \
    do {                                                                           \
        ++::ltest::checkCount();                                                   \
        if (!(cond)) {                                                             \
            ++::ltest::failureCount();                                             \
            std::printf("    [FAIL] %s:%d: CHECK(%s)\n", __FILE__, __LINE__,       \
                        #cond);                                                    \
        }                                                                          \
    } while (0)

#define CHECK_EQ(a, b)                                                             \
    do {                                                                           \
        auto ltest_a_ = (a);                                                       \
        auto ltest_b_ = (b);                                                       \
        ++::ltest::checkCount();                                                   \
        if (!(ltest_a_ == ltest_b_)) {                                            \
            ++::ltest::failureCount();                                             \
            std::printf("    [FAIL] %s:%d: CHECK_EQ(%s, %s)\n", __FILE__,          \
                        __LINE__, #a, #b);                                         \
        }                                                                          \
    } while (0)

#define CHECK_HEX_EQ(actualBytes, expectedHex)                                     \
    do {                                                                           \
        const std::string ltest_actual_ =                                          \
            ::ltest::toHex((actualBytes).data(), (actualBytes).size());            \
        const std::string ltest_expected_ = (expectedHex);                          \
        ++::ltest::checkCount();                                                   \
        if (ltest_actual_ != ltest_expected_) {                                   \
            ++::ltest::failureCount();                                             \
            std::printf("    [FAIL] %s:%d: hex mismatch\n      actual:   %s\n"    \
                        "      expected: %s\n", __FILE__, __LINE__,                \
                        ltest_actual_.c_str(), ltest_expected_.c_str());          \
        }                                                                          \
    } while (0)
