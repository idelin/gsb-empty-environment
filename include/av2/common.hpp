#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace av2 {

using Bytes = std::vector<std::uint8_t>;
using Key128 = std::array<std::uint8_t, 16>;
using Digest256 = std::array<std::uint8_t, 32>;
using Nid = std::array<std::uint8_t, 7>;
using Iv = std::array<std::uint8_t, 16>;

inline constexpr std::uint8_t kPlaintextEks = 0x0F;
inline constexpr std::size_t kEksSlotCount = 15;

void secureZero(void* data, std::size_t size) noexcept;
void secureZero(Bytes& data) noexcept;

bool constantTimeEqual(const std::uint8_t* left,
                       const std::uint8_t* right,
                       std::size_t size) noexcept;

inline bool constantTimeEqual(const Bytes& left, const Bytes& right) noexcept {
    return left.size() == right.size() &&
           constantTimeEqual(left.data(), right.data(), left.size());
}

Nid maskNid(Nid nid) noexcept;
bool nidReservedBitsClear(const Nid& nid) noexcept;
bool nidEqual(const Nid& left, const Nid& right) noexcept;

Bytes toBytes(const std::string& value) noexcept;

}  // namespace av2
