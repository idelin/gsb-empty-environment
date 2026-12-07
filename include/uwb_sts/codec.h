#pragma once

#include <cstddef>
#include <cstdint>
#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace uwb_sts {

void beStore16(std::uint8_t* out, std::uint16_t value);
void beStore32(std::uint8_t* out, std::uint32_t value);
void beStore64(std::uint8_t* out, std::uint64_t value);

std::uint16_t beLoad16(const std::uint8_t* in);
std::uint32_t beLoad32(const std::uint8_t* in);
std::uint64_t beLoad64(const std::uint8_t* in);

std::string hexEncode(const std::uint8_t* data, std::size_t length);
std::string hexEncode(const std::vector<std::uint8_t>& data);

template <std::size_t N>
inline std::string hexEncode(const std::array<std::uint8_t, N>& data) {
    return hexEncode(data.data(), N);
}

// Decodes strict lowercase/uppercase hex without whitespace. Returns nullopt
// on odd length or any non-hex character.
std::optional<std::vector<std::uint8_t>> hexDecode(std::string_view text);

// FNV-1a 64-bit. `basis` allows chaining updates over a logically contiguous
// byte stream (pass the previous return value as the next basis). Used only as
// a replay-cache fingerprint; the cryptographic security boundary is the
// AES-128 STS derivation and the monotonic counter.
std::uint64_t fnv1a64(const std::uint8_t* data, std::size_t length,
                      std::uint64_t basis = 0xcbf29ce484222325ULL);

} // namespace uwb_sts
