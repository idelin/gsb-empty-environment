#include <cstdint>

#include "ibrc/psn.hpp"
#include "test_framework.hpp"

using ibrc::PsnClass;
using ibrc::psn_add;
using ibrc::psn_after;
using ibrc::psn_before;
using ibrc::psn_classify;
using ibrc::psn_delta;
using ibrc::psn_in_window;
using ibrc::psn_normalize;
using ibrc::psn_sub;

TEST_CASE(psn_wraps_from_max_to_zero) {
    CHECK_EQ(psn_normalize(0xFFFFFFu), 0xFFFFFFu);
    CHECK_EQ(psn_normalize(0x1FFFFFFu), 0xFFFFFFu);
    CHECK_EQ(psn_add(0xFFFFFFu, 1u), 0u);
    CHECK_EQ(psn_add(0xFFFFFEu, 3u), 1u);
    CHECK_EQ(psn_sub(0u, 1u), 0xFFFFFFu);
    CHECK_EQ(psn_add(0xFFFFFFu, 0xFFFFFFu), 0xFFFFFEu);
}

TEST_CASE(psn_signed_ring_delta) {
    CHECK_EQ(psn_delta(0u, 0xFFFFFFu), 1);
    CHECK_EQ(psn_delta(0xFFFFFFu, 0u), -1);
    CHECK_EQ(psn_delta(0x10u, 0xFFFFFFu), 0x11);
    CHECK_EQ(psn_delta(0xFFFFFFu, 0x10u), -0x11);
    CHECK_EQ(psn_delta(0x7FFFFFu, 0u), 0x7FFFFF);
    CHECK_EQ(psn_delta(0u, 0x800000u), -0x800000);
    CHECK_EQ(psn_delta(0x800000u, 0u), -0x800000);
    CHECK_TRUE(psn_before(0xFFFFFFu, 0u));
    CHECK_TRUE(psn_after(0u, 0xFFFFFFu));
    CHECK_TRUE(!psn_after(0x800000u, 0u));
}

TEST_CASE(psn_classifies_expected_future_duplicate) {
    CHECK_TRUE(psn_classify(5u, 5u) == PsnClass::Expected);
    CHECK_TRUE(psn_classify(6u, 5u) == PsnClass::Future);
    CHECK_TRUE(psn_classify(4u, 5u) == PsnClass::Duplicate);
    CHECK_TRUE(psn_classify(0xFFFFFFu, 0u) == PsnClass::Duplicate);
    CHECK_TRUE(psn_classify(0u, 0xFFFFFFu) == PsnClass::Future);
    CHECK_TRUE(psn_classify(0x800001u, 1u) == PsnClass::Duplicate);
}

TEST_CASE(psn_window_across_wrap) {
    CHECK_TRUE(psn_in_window(0xFFFFFFu, 0xFFFFFEu, 3u));
    CHECK_TRUE(psn_in_window(0u, 0xFFFFFEu, 3u));
    CHECK_TRUE(psn_in_window(1u, 0xFFFFFFu, 3u));
    CHECK_TRUE(!psn_in_window(2u, 0xFFFFFFu, 3u));
    CHECK_TRUE(!psn_in_window(0xFFFFFFu, 0u, 2u));
}

TEST_CASE(psn_full_cycle_returns_to_start) {
    std::uint32_t psn = 0x123456u;
    for (std::uint32_t index = 0; index < 0x1000000u; index += 0x10001u) {
        psn = psn_add(psn, 0x10001u);
    }
    psn = psn_add(psn, 0x1000000u - 0x10001u * 256u);
    CHECK_EQ(psn, 0x123456u);
}
