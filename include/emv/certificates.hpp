#pragma once

#include "emv/ber_tlv.hpp"
#include "emv/crypto.hpp"

#include <cstdint>

namespace emv {

struct EmvDate {
    std::uint16_t year = 0;
    std::uint8_t month = 0;
};

struct CaPublicKey {
    Bytes rid;
    std::uint8_t index = 0;
    RsaPublicKey key;
};

struct IssuerPublicKey {
    RsaPublicKey key;
    Bytes issuer_identifier;
    Bytes serial_number;
    EmvDate expiry;
    HashAlgorithm hash_algorithm = HashAlgorithm::Sha1;
};

struct IccPublicKey {
    RsaPublicKey key;
    Bytes pan;
    Bytes serial_number;
    EmvDate expiry;
    HashAlgorithm hash_algorithm = HashAlgorithm::Sha1;
};

Result<IssuerPublicKey> verify_issuer_public_key(
    const CaPublicKey& ca,
    const Bytes& certificate,
    const Bytes& remainder,
    const Bytes& exponent,
    const Bytes& pan,
    const EmvDate& today,
    const RsaRecoverFunction& recover,
    const HashFunction& hash);

Result<IccPublicKey> verify_icc_public_key(
    const RsaPublicKey& issuer_key,
    const Bytes& certificate,
    const Bytes& remainder,
    const Bytes& exponent,
    const Bytes& pan,
    const Bytes& static_data,
    const EmvDate& today,
    const RsaRecoverFunction& recover,
    const HashFunction& hash);

Result<Bytes> build_static_auth_data(const Bytes& tag_list,
                                     const std::vector<Tlv>& card_tlvs,
                                     bool require_aip);

bool certificate_date_valid(const EmvDate& expiry, const EmvDate& today);

}  // namespace emv
