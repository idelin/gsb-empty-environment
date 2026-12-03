#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>

#include "dlms/auth/ber.hpp"
#include "dlms/auth/common.hpp"

namespace dlms {
namespace auth {

constexpr std::uint8_t aarq_tag = 0x60;
constexpr std::uint8_t aare_tag = 0x61;

struct AssociationPolicy {
    Oid expected_application_context = ln_referencing_with_ciphering_oid();
    Oid expected_mechanism = hls_gmac_mechanism_oid();
    std::size_t minimum_challenge_length = 8;
    std::size_t maximum_challenge_length = 64;
    bool require_ciphering_context = true;
};

inline AssociationPolicy secure_association_policy() {
    return AssociationPolicy{};
}

struct Aarq {
    Oid application_context;
    Oid mechanism_name;
    SystemTitle sender_system_title;
    std::optional<SystemTitle> receiver_system_title;
    Bytes cto_s;
};

struct Aare {
    Oid application_context;
    Oid mechanism_name;
    SystemTitle sender_system_title;
    std::optional<SystemTitle> receiver_system_title;
    Bytes sto_c;
    std::uint8_t association_result = 0;
    std::uint8_t source_diagnostic = 0x0E;
};

Result<Aarq> parse_aarq(const Bytes& input);
Result<Aarq> parse_aarq(const Bytes& input, const AssociationPolicy& policy);

Result<Aare> parse_aare(const Bytes& input);
Result<Aare> parse_aare(const Bytes& input, const AssociationPolicy& policy);

Bytes build_aarq(const Aarq& aarq);
Bytes build_aare(const Aare& aare);

bool challenge_length_is_valid(const Bytes& challenge, const AssociationPolicy& policy);

}  // namespace auth
}  // namespace dlms
