#pragma once

#include "mioty/common.hpp"

#include <cstdint>

namespace mioty {

// Maximum number of sub-packets per telegram (reassembly bitmap width).
constexpr std::uint8_t MAX_FRAGMENTS = 64;
// Maximum payload bytes carried by a single sub-packet fragment.
constexpr std::uint16_t MAX_FRAGMENT_DATA = 224;

// Plaintext descriptor carried inside an authenticated data frame.
// Wire layout (big-endian):
//   0..1 : telegram id (groups fragments of one telegram)
//   2    : total fragment count (1..MAX_FRAGMENTS)
//   3    : zero-based fragment index (< total)
//   4..5 : fragment data length
//   6..  : fragment data
struct Fragment {
    std::uint16_t telegramId = 0;
    std::uint8_t total = 0;
    std::uint8_t index = 0;
    Bytes data;
};

bool fragmentIsValid(const Fragment& fragment);

Error encodeFragment(const Fragment& fragment, Bytes& output);
Result<Fragment> decodeFragment(const Bytes& plaintext);

} // namespace mioty
