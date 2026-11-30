#ifndef DNSSEC_NSEC3_HPP
#define DNSSEC_NSEC3_HPP

#include <array>
#include <cstdint>
#include <set>
#include <vector>

#include "dnssec/common.hpp"

namespace dnssec {

using Nsec3Hash = std::array<std::uint8_t, kSha1Length>;

// Parsed representation of an NSEC3 RDATA (RFC 5155 section 3.2):
//
//     +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
//     |  Hash Alg.    |     Flags     |         Iterations           |
//     +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
//     |  Salt Length  |                     Salt ...
//     +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
//     |  Hash Length  |             Next Hashed Owner Name ...
//     +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
//     |                   Type Bit Maps ...
//     +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
class Nsec3Rdata {
public:
    static Result<Nsec3Rdata> parse(const std::uint8_t* data, std::size_t length);
    static Result<Nsec3Rdata> parse(const std::vector<std::uint8_t>& data);

    std::uint8_t hash_algorithm() const noexcept { return hash_algorithm_; }
    std::uint8_t flags() const noexcept { return flags_; }
    bool opt_out() const noexcept { return (flags_ & 0x01U) != 0U; }
    std::uint16_t iterations() const noexcept { return iterations_; }
    const std::vector<std::uint8_t>& salt() const noexcept { return salt_; }
    const Nsec3Hash& next_hashed_owner() const noexcept { return next_hashed_; }
    const std::set<std::uint16_t>& types() const noexcept { return types_; }

    bool has_type(std::uint16_t rtype) const {
        return types_.find(rtype) != types_.end();
    }

private:
    std::uint8_t hash_algorithm_ = 0;
    std::uint8_t flags_ = 0;
    std::uint16_t iterations_ = 0;
    std::vector<std::uint8_t> salt_;
    Nsec3Hash next_hashed_{};
    std::set<std::uint16_t> types_;
};

// An NSEC3 record pairs the RDATA with its own owner hash.  In a real
// resolver the owner hash is taken from the wire owner name (a single
// Base32Hex label); tests construct records directly.
struct Nsec3Record {
    Nsec3Hash owner{};
    Nsec3Rdata rdata{};
};

}  // namespace dnssec

#endif  // DNSSEC_NSEC3_HPP
