#pragma once

#include "p25_security/aes.hpp"

#include <map>
#include <set>

namespace p25sec {

struct PrincipalKey {
    std::uint32_t unit_id = 0;
    std::uint16_t nac = 0;

    bool operator<(const PrincipalKey& other) const noexcept {
        if (unit_id != other.unit_id) {
            return unit_id < other.unit_id;
        }
        return nac < other.nac;
    }

    bool operator==(const PrincipalKey& other) const noexcept {
        return unit_id == other.unit_id && nac == other.nac;
    }
};

struct Challenge {
    PrincipalKey principal{};
    Rs rs{};
};

struct LlaVerification {
    bool accepted = false;
    Error error = Error::Ok;
    std::uint32_t expected_res1 = 0;
    std::uint32_t provided_res1 = 0;
};

bool valid_rs_length(const Byte* data, std::size_t size) noexcept;
Rs rs_from_bytes(const Byte* data, std::size_t size, bool& valid) noexcept;

std::uint32_t compute_res1(const Aes128Key& lla_key, std::uint32_t unit_id,
                          std::uint16_t nac, const Rs& rs);

class LlaStateMachine {
public:
    void provision_key(const PrincipalKey& principal, const Aes128Key& key);
    bool has_principal(const PrincipalKey& principal) const;

    Error issue_challenge(const PrincipalKey& principal, const Rs& rs);
    Error issue_challenge(std::uint32_t unit_id, std::uint16_t nac, const Rs& rs);

    LlaVerification verify_response(const PrincipalKey& principal, const Rs& rs,
                                    std::uint32_t res1);
    LlaVerification verify_response(std::uint32_t unit_id, std::uint16_t nac,
                                    const Rs& rs, std::uint32_t res1);

    std::size_t consumed_seed_count(const PrincipalKey& principal) const;
    void clear_consumed_seeds(const PrincipalKey& principal);
    void reset();

private:
    std::map<PrincipalKey, Aes128Key> keys_;
    std::map<PrincipalKey, std::set<Rs>> consumed_rs_;
    std::map<PrincipalKey, Rs> pending_rs_;
    std::set<PrincipalKey> pending_principals_;
};

} // namespace p25sec
