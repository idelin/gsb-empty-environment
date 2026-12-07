#pragma once

#include "uwb_sts/uwb_sts.h"

#include <array>
#include <cstdlib>
#include <cstdint>

namespace uwb_test {

template <std::size_t N>
std::array<std::uint8_t, N> hexArray(const char* hex) {
    std::optional<std::vector<std::uint8_t>> decoded = uwb_sts::hexDecode(hex);
    if (!decoded.has_value() || decoded->size() != N) {
        std::fprintf(stderr, "invalid hex fixture: %s\n", hex);
        std::abort();
    }
    std::array<std::uint8_t, N> out{};
    for (std::size_t i = 0; i < N; ++i) {
        out[i] = (*decoded)[i];
    }
    return out;
}

inline uwb_sts::Aes128Key testKey() {
    return hexArray<16>("000102030405060708090a0b0c0d0e0f");
}

inline uwb_sts::VUpper testUpper() {
    return hexArray<12>("0102030405060708090a0b0c");
}

inline uwb_sts::TimingPolicy strictPolicy() {
    uwb_sts::TimingPolicy policy;
    policy.reject_sp0 = true;
    policy.minimum_mode = uwb_sts::StsMode::Sp1;
    policy.enforce_freshness = true;
    policy.frame_max_age_ns = 10'000'000'000LL;
    policy.min_tof_ns = 0;
    policy.max_tof_ns = 200; // ~60 m car-key / gateway range
    policy.sts_twr_consistency_ns = 8;
    policy.ed_lc_tolerance_ns = 16;
    return policy;
}

// Build a TWR exchange whose computed ToF is exactly tof_ns.
inline uwb_sts::RangingTimestamps makeTwr(std::int64_t tof_ns,
                                         std::int64_t turnaround_ns = 5000) {
    return {0, tof_ns, tof_ns + turnaround_ns, 2 * tof_ns + turnaround_ns};
}

} // namespace uwb_test
