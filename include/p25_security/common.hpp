#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace p25sec {

using Byte = std::uint8_t;
using Bytes = std::vector<Byte>;
using Mi = std::array<Byte, 9>;
using Rs = std::array<Byte, 10>;
using Aes128Key = std::array<Byte, 16>;
using Aes256Key = std::array<Byte, 32>;
using AesBlock = std::array<Byte, 16>;

constexpr Byte kAlgidClear = 0x80;
constexpr Byte kAlgidAes256 = 0x84;
constexpr Byte kAlgidAes128 = 0x85;
constexpr Byte kAlgidAes256OfbFraming = 0x89;

constexpr std::uint16_t kNacMask = 0x0FFFU;
constexpr std::uint32_t kUnitIdMask = 0x00FFFFFFU;

enum class Error {
    Ok = 0,
    InvalidArgument,
    BufferTooSmall,
    InvalidBitLayout,
    InvalidNac,
    InvalidUnitId,
    InvalidRs,
    InvalidMi,
    UnsupportedAlgid,
    PlaintextDowngrade,
    NacMismatch,
    UnitMismatch,
    SyncDesynchronization,
    MiReplay,
    ChallengeReplay,
    BadResponse,
    UnknownPrincipal,
    InvalidKeyLength,
    CryptoFailure,
};

const char* error_name(Error error);
std::string error_description(Error error);

bool constant_time_equal(const Byte* left, const Byte* right, std::size_t length) noexcept;
bool constant_time_equal(const Bytes& left, const Bytes& right) noexcept;
bool constant_time_equal(const AesBlock& left, const AesBlock& right) noexcept;

std::string hex_encode(const Byte* data, std::size_t length);
std::string hex_encode(const Bytes& data);
std::string hex_encode(const Mi& data);
std::string hex_encode(const Rs& data);

template <std::size_t Size>
std::string hex_encode(const std::array<Byte, Size>& data) {
    return hex_encode(data.data(), data.size());
}

Bytes hex_decode(const std::string& text);

std::uint16_t load_be16(const Byte* data) noexcept;
std::uint32_t load_be24(const Byte* data) noexcept;
std::uint32_t load_be32(const Byte* data) noexcept;
std::uint64_t load_be64(const Byte* data) noexcept;

void store_be16(Byte* data, std::uint16_t value) noexcept;
void store_be24(Byte* data, std::uint32_t value) noexcept;
void store_be32(Byte* data, std::uint32_t value) noexcept;
void store_be64(Byte* data, std::uint64_t value) noexcept;

bool is_valid_nac(std::uint16_t nac) noexcept;
bool is_valid_unit_id(std::uint32_t unit_id) noexcept;

} // namespace p25sec
