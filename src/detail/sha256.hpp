#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace macho_audit::detail {

using Digest = std::array<std::uint8_t, 32>;

[[nodiscard]] Digest sha256(const std::uint8_t* data, std::size_t size) noexcept;
[[nodiscard]] std::string hex(const Digest& digest);
[[nodiscard]] bool all_zero(const std::uint8_t* data, std::size_t size) noexcept;

}  // namespace macho_audit::detail
