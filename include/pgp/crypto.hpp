#pragma once

#include "pgp/types.hpp"

#include <array>
#include <cstdint>
#include <string>

namespace pgp {

struct Sha1Digest {
    std::array<std::uint8_t, 20> bytes{};
};

struct Sha256Digest {
    std::array<std::uint8_t, 32> bytes{};
};

[[nodiscard]] Sha1Digest sha1(ByteView input) noexcept;
[[nodiscard]] Sha256Digest sha256(ByteView input) noexcept;

[[nodiscard]] std::string to_hex(ByteView bytes);
[[nodiscard]] std::string to_hex(const Sha1Digest& digest);
[[nodiscard]] std::string to_hex(const Sha256Digest& digest);

}  // namespace pgp
