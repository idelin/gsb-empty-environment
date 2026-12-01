#include "maglev/flow.h"

#include <cstdint>
#include <string_view>

namespace maglev {
namespace {

constexpr std::uint64_t kFnvOffsetBasis = 14695981039346656037ULL;
constexpr std::uint64_t kFnvPrime = 1099511628211ULL;

[[nodiscard]] std::uint64_t mix64(std::uint64_t value) noexcept {
    value += 0x9E3779B97F4A7C15ULL;
    value = (value ^ (value >> 30U)) * 0xBF58476D1CE4E5B9ULL;
    value = (value ^ (value >> 27U)) * 0x94D049BB133111EBULL;
    return value ^ (value >> 31U);
}

void hash_byte(std::uint64_t& hash, std::uint8_t byte) noexcept {
    hash ^= static_cast<std::uint64_t>(byte);
    hash *= kFnvPrime;
}

void hash_u16(std::uint64_t& hash, std::uint16_t value) noexcept {
    hash_byte(hash, static_cast<std::uint8_t>(value & 0xFFU));
    hash_byte(hash, static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
}

void hash_address(std::uint64_t& hash, const IpAddress& address) noexcept {
    hash_byte(hash, static_cast<std::uint8_t>(address.family));
    const std::size_t byte_count = address.is_ipv4() ? 4U : 16U;
    for (std::size_t index = 0; index < byte_count; ++index) {
        hash_byte(hash, address.bytes[index]);
    }
}

}  // namespace

std::size_t flow_key_hash(const FlowKey& key) noexcept {
    std::uint64_t hash = kFnvOffsetBasis;
    hash_address(hash, key.source);
    hash_address(hash, key.destination);
    hash_u16(hash, key.source_port);
    hash_u16(hash, key.destination_port);
    hash_byte(hash, key.protocol);
    return static_cast<std::size_t>(mix64(hash));
}

}  // namespace maglev
