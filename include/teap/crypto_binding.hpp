#pragma once

#include "teap/bytes.hpp"
#include "teap/protocol.hpp"
#include "teap/sha256.hpp"
#include "teap/status.hpp"
#include "teap/tlv.hpp"

#include <array>
#include <functional>

namespace teap {

constexpr std::size_t CB_VERSION_OFFSET = 0;
constexpr std::size_t CB_RECEIVED_VERSION_OFFSET = 1;
constexpr std::size_t CB_SUBTYPE_OFFSET = 2;
constexpr std::size_t CB_FLAGS_OFFSET = 3;
constexpr std::size_t CB_NONCE_OFFSET = 4;
constexpr std::size_t CB_EMSK_MAC_OFFSET =
    CB_NONCE_OFFSET + CRYPTO_BINDING_NONCE_LENGTH;
constexpr std::size_t CB_MSK_MAC_OFFSET =
    CB_EMSK_MAC_OFFSET + COMPOUND_MAC_LENGTH;
constexpr std::size_t CB_VALUE_LENGTH = CRYPTO_BINDING_VALUE_LENGTH;
constexpr std::size_t CB_RAW_EMSK_MAC_OFFSET = 4 + CB_EMSK_MAC_OFFSET;
constexpr std::size_t CB_RAW_MSK_MAC_OFFSET = 4 + CB_MSK_MAC_OFFSET;

struct RoundKeyMaterial {
    Bytes msk;
    Bytes emsk;
};

struct CompoundKeys {
    std::array<Byte, COMPOUND_MAC_LENGTH> msk_cmk{};
    std::array<Byte, COMPOUND_MAC_LENGTH> emsk_cmk{};
    Bytes msk_simck;
    Bytes emsk_simck;
};

class CompoundKeyDeriver {
public:
    CompoundKeyDeriver(Bytes s_imck0, HmacSha256Callback hmac = {});

    Status advance(const RoundKeyMaterial& keys, CompoundKeys& result);

    const Bytes& msk_chain_seed() const noexcept { return msk_simck_; }
    const Bytes& emsk_chain_seed() const noexcept { return emsk_simck_; }

private:
    Status advance_chain(Bytes& current_s_imck, ByteView inner_key,
                         std::array<Byte, COMPOUND_MAC_LENGTH>& cmk);

    Bytes msk_simck_;
    Bytes emsk_simck_;
    HmacSha256Callback hmac_;
};

struct BindingPolicy {
    std::uint8_t teap_version = TEAP_VERSION_1;
    std::uint8_t expected_received_version = TEAP_VERSION_1;
    BindingSubType expected_subtype = BindingSubType::Response;
    BindingRequirement requirement = BindingRequirement::EmskAndMsk;
    bool strict_flags = true;
};

struct BindingBufferContext {
    std::uint8_t eap_type = EAP_TYPE_TEAP;
    bool include_eap_type = true;
    ByteView server_outer_tlvs;
    ByteView peer_outer_tlvs;
};

struct CryptoBinding {
    std::uint8_t version = 0;
    std::uint8_t received_version = 0;
    std::uint8_t subtype = 0;
    std::uint8_t flags_raw = 0;
    BindingLevel level = BindingLevel::ZeroMsk;
    std::array<Byte, CRYPTO_BINDING_NONCE_LENGTH> nonce{};
    std::array<Byte, COMPOUND_MAC_LENGTH> emsk_mac{};
    std::array<Byte, COMPOUND_MAC_LENGTH> msk_mac{};
    Bytes raw_tlv;
};

struct BindingVerificationResult {
    BindingLevel level = BindingLevel::ZeroMsk;
    std::array<Byte, COMPOUND_MAC_LENGTH> computed_emsk_mac{};
    std::array<Byte, COMPOUND_MAC_LENGTH> computed_msk_mac{};
    bool emsk_verified = false;
    bool msk_verified = false;
};

struct CryptoBindingBuildParams {
    std::uint8_t version = TEAP_VERSION_1;
    std::uint8_t received_version = TEAP_VERSION_1;
    BindingSubType subtype = BindingSubType::Request;
    BindingLevel level = BindingLevel::EmskAndMsk;
    std::array<Byte, CRYPTO_BINDING_NONCE_LENGTH> nonce{};
    const CompoundKeys* keys = nullptr;
    BindingBufferContext context;
    HmacSha256Callback hmac;
};

Status parse_crypto_binding(const TlvRecord& tlv, CryptoBinding& binding);

Bytes build_compound_mac_buffer(ByteView raw_crypto_binding_tlv,
                                 const BindingBufferContext& context);

std::array<Byte, COMPOUND_MAC_LENGTH> compute_compound_mac(
    ByteView cmk, ByteView buffer, const HmacSha256Callback& hmac);

Status verify_crypto_binding(const CryptoBinding& binding, ByteView expected_nonce,
                             const CompoundKeys& keys,
                             const BindingBufferContext& context,
                             const BindingPolicy& policy,
                             const HmacSha256Callback& hmac,
                             BindingVerificationResult& result);

Status build_crypto_binding_tlv(const CryptoBindingBuildParams& params,
                                 TlvRecord& output);

Bytes derive_teap_imsk(ByteView inner_key, const HmacSha256Callback& hmac);

Bytes teap_prf_sha256(ByteView secret, ByteView label, ByteView optional_data,
                     std::size_t output_length, const HmacSha256Callback& hmac);

} // namespace teap
