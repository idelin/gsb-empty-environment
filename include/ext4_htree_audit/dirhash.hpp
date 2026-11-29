#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace ext4_htree_audit {

using HashSeed = std::array<std::uint32_t, 4>;

struct DirectoryHash {
    std::uint32_t hash;
    std::uint32_t minor_hash;
};

// Linux ext4fs_dirhash() DX_HASH_TEA ("signed" input variant).
// The returned major hash has its least-significant bit cleared.
[[nodiscard]] DirectoryHash dir_hash_tea(std::string_view name,
                                         const HashSeed& seed) noexcept;

[[nodiscard]] std::uint32_t dir_hash_tea_major(std::string_view name,
                                               const HashSeed& seed) noexcept;

}  // namespace ext4_htree_audit
