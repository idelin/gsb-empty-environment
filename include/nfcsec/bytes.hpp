#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace nfcsec {

// Opaque byte string used for keys, challenges, PDUs and payloads.
using Bytes = std::vector<std::uint8_t>;

Bytes bytes_from_hex(const std::string& hex);
std::string bytes_to_hex(const Bytes& data);
std::string bytes_to_hex(const std::uint8_t* data, std::size_t length);

void append_u8(Bytes& out, std::uint8_t value);
void append_be16(Bytes& out, std::uint16_t value);
void append_be32(Bytes& out, std::uint32_t value);
void append_bytes(Bytes& out, const Bytes& input);
void append_bytes(Bytes& out, const std::uint8_t* data, std::size_t length);

std::uint16_t read_be16(const std::uint8_t* p) noexcept;
std::uint32_t read_be32(const std::uint8_t* p) noexcept;

// Constant-time comparison of equal-length buffers.
bool constant_time_equal(const std::uint8_t* a, const std::uint8_t* b,
                         std::size_t length) noexcept;
bool constant_time_equal(const Bytes& a, const Bytes& b) noexcept;

// Best-effort secret wipe (the compiler cannot optimise the store away).
void secure_zero(void* data, std::size_t length) noexcept;

// Cryptographically strong bytes for challenges when the caller does not
// inject its own random source. Uses the platform CSPRNG where available.
Bytes secure_random_bytes(std::size_t length);

}  // namespace nfcsec
