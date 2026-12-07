#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace pkmv2 {

using Byte = std::uint8_t;
using Bytes = std::vector<Byte>;

template <std::size_t N>
using FixedBytes = std::array<Byte, N>;

constexpr std::size_t kAesBlockSize = 16;
constexpr std::size_t kAes128KeySize = 16;
constexpr std::size_t kCmacTagSize = 16;
constexpr std::size_t kCcmTagSize = 16;
constexpr std::size_t kRandomSize = 16;
constexpr std::size_t kCcmNonceLength = 11;
constexpr std::size_t kEksCount = 4;

Bytes makeBytes(const std::string& text);

std::string toHex(const Byte* data, std::size_t size);
std::string toHex(const Bytes& data);

template <std::size_t N>
std::string toHex(const FixedBytes<N>& data) {
    return toHex(data.data(), N);
}

Bytes fromHex(const std::string& hex);

void secureZero(Byte* data, std::size_t size);

template <std::size_t N>
void secureZero(FixedBytes<N>& value) {
    secureZero(value.data(), N);
}

bool constantTimeEquals(const Byte* left, const Byte* right, std::size_t size);

template <std::size_t N>
bool constantTimeEquals(const FixedBytes<N>& left, const FixedBytes<N>& right) {
    return constantTimeEquals(left.data(), right.data(), N);
}

std::uint16_t loadBe16(const Byte* data);
std::uint32_t loadBe32(const Byte* data);
std::uint64_t loadBe64(const Byte* data);

void storeBe16(Byte* out, std::uint16_t value);
void storeBe32(Byte* out, std::uint32_t value);
void storeBe64(Byte* out, std::uint64_t value);

std::uint32_t loadLe32(const Byte* data);
void storeLe32(Byte* out, std::uint32_t value);

}  // namespace pkmv2
