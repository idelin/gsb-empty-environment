#include "p25_security/lla.hpp"

#include <algorithm>

namespace p25sec {

bool valid_rs_length(const Byte* data, std::size_t size) noexcept {
    return data != nullptr && size == Rs{}.size();
}

Rs rs_from_bytes(const Byte* data, std::size_t size, bool& valid) noexcept {
    Rs rs{};
    valid = valid_rs_length(data, size);
    if (valid) {
        std::copy(data, data + rs.size(), rs.begin());
    }
    return rs;
}

std::uint32_t compute_res1(const Aes128Key& lla_key, std::uint32_t unit_id,
                          std::uint16_t nac, const Rs& rs) {
    Bytes transcript;
    transcript.reserve(32);
    static const Byte kDomain[] = {'P', '2', '5', '-', 'L', 'L', 'A', '-', 'R', 'E', 'S', '1', 0x01};
    transcript.insert(transcript.end(), std::begin(kDomain), std::end(kDomain));

    Byte context[5];
    store_be24(context, unit_id);
    store_be16(context + 3, nac);
    transcript.insert(transcript.end(), context, context + sizeof(context));
    transcript.insert(transcript.end(), rs.begin(), rs.end());

    const Bytes mac = aes128_cbc_mac(lla_key, transcript);
    return load_be32(mac.data());
}

void LlaStateMachine::provision_key(const PrincipalKey& principal, const Aes128Key& key) {
    keys_[principal] = key;
}

bool LlaStateMachine::has_principal(const PrincipalKey& principal) const {
    return keys_.find(principal) != keys_.end();
}

Error LlaStateMachine::issue_challenge(const PrincipalKey& principal, const Rs& rs) {
    if (!is_valid_unit_id(principal.unit_id)) {
        return Error::InvalidUnitId;
    }
    if (!is_valid_nac(principal.nac)) {
        return Error::InvalidNac;
    }
    if (keys_.find(principal) == keys_.end()) {
        return Error::UnknownPrincipal;
    }

    const auto consumed = consumed_rs_.find(principal);
    if (consumed != consumed_rs_.end() && consumed->second.find(rs) != consumed->second.end()) {
        return Error::ChallengeReplay;
    }

    pending_rs_[principal] = rs;
    pending_principals_.insert(principal);
    return Error::Ok;
}

Error LlaStateMachine::issue_challenge(std::uint32_t unit_id, std::uint16_t nac, const Rs& rs) {
    return issue_challenge(PrincipalKey{unit_id, nac}, rs);
}

LlaVerification LlaStateMachine::verify_response(const PrincipalKey& principal, const Rs& rs,
                                                 std::uint32_t res1) {
    LlaVerification verification;
    verification.provided_res1 = res1;

    if (!is_valid_unit_id(principal.unit_id)) {
        verification.error = Error::InvalidUnitId;
        return verification;
    }
    if (!is_valid_nac(principal.nac)) {
        verification.error = Error::InvalidNac;
        return verification;
    }

    const auto key_iterator = keys_.find(principal);
    if (key_iterator == keys_.end()) {
        verification.error = Error::UnknownPrincipal;
        return verification;
    }

    const auto consumed = consumed_rs_.find(principal);
    if (consumed != consumed_rs_.end() && consumed->second.find(rs) != consumed->second.end()) {
        verification.error = Error::ChallengeReplay;
        return verification;
    }

    const auto pending = pending_rs_.find(principal);
    if (pending == pending_rs_.end() || !pending_principals_.count(principal) ||
        pending->second != rs) {
        verification.error = Error::ChallengeReplay;
        return verification;
    }

    verification.expected_res1 = compute_res1(key_iterator->second, principal.unit_id,
                                             principal.nac, rs);
    Byte expected_bytes[4];
    Byte provided_bytes[4];
    store_be32(expected_bytes, verification.expected_res1);
    store_be32(provided_bytes, res1);
    if (!constant_time_equal(expected_bytes, provided_bytes, sizeof(expected_bytes))) {
        verification.error = Error::BadResponse;
        return verification;
    }

    consumed_rs_[principal].insert(rs);
    pending_rs_.erase(principal);
    pending_principals_.erase(principal);
    verification.accepted = true;
    verification.error = Error::Ok;
    return verification;
}

LlaVerification LlaStateMachine::verify_response(std::uint32_t unit_id, std::uint16_t nac,
                                                const Rs& rs, std::uint32_t res1) {
    return verify_response(PrincipalKey{unit_id, nac}, rs, res1);
}

std::size_t LlaStateMachine::consumed_seed_count(const PrincipalKey& principal) const {
    const auto iterator = consumed_rs_.find(principal);
    return iterator == consumed_rs_.end() ? 0U : iterator->second.size();
}

void LlaStateMachine::clear_consumed_seeds(const PrincipalKey& principal) {
    consumed_rs_.erase(principal);
}

void LlaStateMachine::reset() {
    keys_.clear();
    consumed_rs_.clear();
    pending_rs_.clear();
    pending_principals_.clear();
}

} // namespace p25sec
