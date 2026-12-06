#pragma once

#include "av2/common.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace av2 {

inline constexpr std::uint32_t kDefaultNmkIterations = 10000U;
inline constexpr std::uint32_t kDefaultNidIterations = 1000U;
inline constexpr std::uint32_t kDefaultNekIterations = 1000U;

struct NetworkMaterial {
    Key128 nmk{};
    Nid nid{};
};

Key128 deriveNmk(const std::string& passphrase,
                 const Bytes& networkSalt,
                 std::uint32_t iterations = kDefaultNmkIterations);

Nid deriveNidFromNmk(const Key128& nmk,
                     std::uint32_t iterations = kDefaultNidIterations);

Key128 deriveNek(const Key128& nmk,
                 const Nid& nid,
                 std::uint8_t eks,
                 std::uint32_t iterations = kDefaultNekIterations);

NetworkMaterial deriveNetworkMaterial(
    const std::string& passphrase,
    const Bytes& networkSalt,
    std::uint32_t iterations = kDefaultNmkIterations);

}  // namespace av2
