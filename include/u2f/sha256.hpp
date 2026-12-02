#pragma once

#include "u2f/bytes.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace u2f {

using Sha256Digest = std::array<uint8_t, 32>;

// Streaming FIPS 180-4 SHA-256. The implementation is standalone C++17 with
// no external dependencies and is safe for use in embedded authentication
// cores.
class Sha256 {
public:
    Sha256() noexcept;

    void reset() noexcept;
    void update(const uint8_t* data, std::size_t size) noexcept;
    void update(Bytes data) noexcept { update(data.data(), data.size()); }
    void update(std::string_view data) noexcept {
        update(reinterpret_cast<const uint8_t*>(data.data()), data.size());
    }

    Sha256Digest finalize() noexcept;

private:
    void transform(const uint8_t block[64]) noexcept;

    std::array<uint32_t, 8> state_{};
    std::array<uint8_t, 64> buffer_{};
    uint64_t bit_length_ = 0;
    std::size_t buffer_length_ = 0;
};

Sha256Digest sha256(const uint8_t* data, std::size_t size) noexcept;
Sha256Digest sha256(Bytes data) noexcept;
Sha256Digest sha256(std::string_view data) noexcept;

// Convenience hex encoding (lowercase), primarily for diagnostics and tests.
std::string to_hex(const uint8_t* data, std::size_t size);
std::string to_hex(const Sha256Digest& digest);

} // namespace u2f
