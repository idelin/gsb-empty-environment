#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace kyber {

// The three Kyber-style scheduling domains.  Several aliases are provided so
// kernel glue code can use the terminology native to its block layer.
enum class Domain : std::uint8_t {
    Read = 0,
    SyncRead = Read,

    Write = 1,
    SyncWrite = Write,
    Flush = Write,

    Writeback = 2,
    BackgroundWriteback = Writeback,
    Discard = Writeback,
    Interference = Writeback,
};

inline constexpr std::size_t kDomainCount = 3U;

inline constexpr std::array<Domain, kDomainCount> kAllDomains = {
    Domain::Read,
    Domain::Write,
    Domain::Writeback,
};

inline constexpr std::size_t domain_index(Domain domain) noexcept {
    return static_cast<std::size_t>(domain);
}

inline constexpr bool is_valid_domain(Domain domain) noexcept {
    return domain_index(domain) < kDomainCount;
}

inline const char* domain_name(Domain domain) noexcept {
    switch (domain_index(domain)) {
    case 0U:
        return "read";
    case 1U:
        return "write";
    case 2U:
        return "writeback";
    default:
        return "unknown";
    }
}

inline constexpr Domain canonical_domain(Domain domain) noexcept {
    return kAllDomains[domain_index(domain) % kDomainCount];
}

using IoDomain = Domain;
using SchedulingDomain = Domain;

inline constexpr Domain kReadDomain = Domain::Read;
inline constexpr Domain kWriteDomain = Domain::Write;
inline constexpr Domain kWritebackDomain = Domain::Writeback;

} // namespace kyber
