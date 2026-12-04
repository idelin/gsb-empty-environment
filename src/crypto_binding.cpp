#include "teap/crypto_binding.hpp"

#include <cstring>
#include <stdexcept>

namespace teap {

namespace {

std::array<Byte, 32> invoke_hmac(const HmacSha256Callback& hmac, ByteView key,
                                  ByteView message) {
    if (hmac) {
        return hmac(key, message);
    }
    return default_hmac_sha256_callback(key, message);
}

Bytes p_hash_sha256(ByteView secret, ByteView seed, std::size_t output_length,
                    const HmacSha256Callback& hmac) {
    Bytes current_a(seed.data(), seed.data() + seed.size());
    Bytes output;
    output.reserve(output_length);

    while (output.size() < output_length) {
        const auto next_a = invoke_hmac(hmac, ByteView(current_a), seed);
        current_a.assign(next_a.begin(), next_a.end());

        Bytes block_input = concatenate({ByteView(current_a), seed});
        const auto block = invoke_hmac(hmac, ByteView(secret), ByteView(block_input));
        const std::size_t remaining = output_length - output.size();
        const std::size_t copied = std::min(remaining, block.size());
        output.insert(output.end(), block.begin(), block.begin() + copied);
    }
    return output;
}

void copy_mac_to_tlv(Bytes& tlv, std::size_t offset,
                     const std::array<Byte, COMPOUND_MAC_LENGTH>& mac) {
    std::memcpy(tlv.data() + offset, mac.data(), COMPOUND_MAC_LENGTH);
}

} // namespace

Bytes teap_prf_sha256(ByteView secret, ByteView label, ByteView optional_data,
                      std::size_t output_length, const HmacSha256Callback& hmac) {
    Bytes seed;
    seed.reserve(label.size() + 1 + optional_data.size() + 2);
    seed.insert(seed.end(), label.data(), label.data() + label.size());
    seed.push_back(0x00);
    seed.insert(seed.end(), optional_data.data(), optional_data.data() + optional_data.size());
    Byte length_bytes[2];
    store_be16(length_bytes, static_cast<std::uint16_t>(output_length));
    seed.insert(seed.end(), length_bytes, length_bytes + 2);
    return p_hash_sha256(secret, ByteView(seed), output_length, hmac);
}

Bytes derive_teap_imsk(ByteView inner_key, const HmacSha256Callback& hmac) {
    if (inner_key.empty()) {
        return Bytes(CRYPTO_BINDING_NONCE_LENGTH, 0x00);
    }
    const Bytes prf_output =
        teap_prf_sha256(inner_key, ByteView("TEAPbindkey@ietf.org"), ByteView{}, 64, hmac);
    return Bytes(prf_output.begin(),
                  prf_output.begin() + CRYPTO_BINDING_NONCE_LENGTH);
}

CompoundKeyDeriver::CompoundKeyDeriver(Bytes s_imck0, HmacSha256Callback hmac)
    : msk_simck_(std::move(s_imck0)), emsk_simck_(msk_simck_),
      hmac_(hmac ? std::move(hmac)
                 : HmacSha256Callback(default_hmac_sha256_callback)) {}

Status CompoundKeyDeriver::advance_chain(
    Bytes& current_s_imck, ByteView inner_key,
    std::array<Byte, COMPOUND_MAC_LENGTH>& cmk) {
    if (current_s_imck.empty()) {
        return Status::failure(ErrorCode::InvalidArgument,
                               "S-IMCK seed must not be empty");
    }

    const Bytes imsk = derive_teap_imsk(inner_key, hmac_);
    const Bytes imck =
        teap_prf_sha256(ByteView(current_s_imck), ByteView("Inner Methods Compound Keys"),
                        ByteView(imsk), 60, hmac_);
    if (imck.size() != 60) {
        return Status::failure(ErrorCode::InternalCryptoError,
                               "compound key PRF returned an unexpected length");
    }

    current_s_imck.assign(imck.begin(), imck.begin() + 40);
    std::copy(imck.begin() + 40, imck.end(), cmk.begin());
    return Status::success();
}

Status CompoundKeyDeriver::advance(const RoundKeyMaterial& keys, CompoundKeys& result) {
    result = CompoundKeys{};
    Status msk_status = advance_chain(msk_simck_, ByteView(keys.msk), result.msk_cmk);
    if (!msk_status.ok()) {
        return msk_status;
    }
    Status emsk_status = advance_chain(emsk_simck_, ByteView(keys.emsk), result.emsk_cmk);
    if (!emsk_status.ok()) {
        return emsk_status;
    }
    result.msk_simck = msk_simck_;
    result.emsk_simck = emsk_simck_;
    return Status::success();
}

Status parse_crypto_binding(const TlvRecord& tlv, CryptoBinding& binding) {
    if (tlv.type != static_cast<std::uint16_t>(TlvType::CryptoBinding)) {
        return Status::failure(ErrorCode::InvalidCryptoBindingLength,
                               "TLV is not Crypto-Binding (type 12)");
    }
    if (tlv.value.size() != CB_VALUE_LENGTH) {
        return Status::failure(ErrorCode::InvalidCryptoBindingLength,
                               "Crypto-Binding value length must be 76 octets");
    }
    if (tlv.raw.size() != 4 + CB_VALUE_LENGTH) {
        return Status::failure(ErrorCode::InvalidCryptoBindingLength,
                               "Crypto-Binding TLV raw length is inconsistent");
    }

    CryptoBinding parsed;
    const Byte* value = tlv.value.data();
    parsed.version = value[CB_VERSION_OFFSET];
    parsed.received_version = value[CB_RECEIVED_VERSION_OFFSET];
    parsed.subtype = value[CB_SUBTYPE_OFFSET];
    parsed.flags_raw = value[CB_FLAGS_OFFSET];
    parsed.level = static_cast<BindingLevel>(parsed.flags_raw & 0x03u);
    std::memcpy(parsed.nonce.data(), value + CB_NONCE_OFFSET,
                CRYPTO_BINDING_NONCE_LENGTH);
    std::memcpy(parsed.emsk_mac.data(), value + CB_EMSK_MAC_OFFSET, COMPOUND_MAC_LENGTH);
    std::memcpy(parsed.msk_mac.data(), value + CB_MSK_MAC_OFFSET, COMPOUND_MAC_LENGTH);
    parsed.raw_tlv = tlv.raw;
    binding = std::move(parsed);
    return Status::success();
}

Bytes build_compound_mac_buffer(ByteView raw_crypto_binding_tlv,
                                 const BindingBufferContext& context) {
    if (raw_crypto_binding_tlv.size() < CB_RAW_MSK_MAC_OFFSET + COMPOUND_MAC_LENGTH) {
        throw std::invalid_argument("Crypto-Binding raw TLV is too short for MAC fields");
    }

    Bytes buffer(raw_crypto_binding_tlv.data(),
                 raw_crypto_binding_tlv.data() + raw_crypto_binding_tlv.size());
    std::fill(buffer.begin() + CB_RAW_EMSK_MAC_OFFSET,
              buffer.begin() + CB_RAW_EMSK_MAC_OFFSET + COMPOUND_MAC_LENGTH, Byte{0});
    std::fill(buffer.begin() + CB_RAW_MSK_MAC_OFFSET,
              buffer.begin() + CB_RAW_MSK_MAC_OFFSET + COMPOUND_MAC_LENGTH, Byte{0});

    if (context.include_eap_type) {
        buffer.push_back(context.eap_type);
    }
    buffer.insert(buffer.end(), context.server_outer_tlvs.data(),
                  context.server_outer_tlvs.data() + context.server_outer_tlvs.size());
    buffer.insert(buffer.end(), context.peer_outer_tlvs.data(),
                  context.peer_outer_tlvs.data() + context.peer_outer_tlvs.size());
    return buffer;
}

std::array<Byte, COMPOUND_MAC_LENGTH> compute_compound_mac(
    ByteView cmk, ByteView buffer, const HmacSha256Callback& hmac) {
    const auto full_mac = invoke_hmac(hmac, cmk, buffer);
    std::array<Byte, COMPOUND_MAC_LENGTH> compound_mac{};
    std::memcpy(compound_mac.data(), full_mac.data(), COMPOUND_MAC_LENGTH);
    return compound_mac;
}

Status verify_crypto_binding(const CryptoBinding& binding, ByteView expected_nonce,
                             const CompoundKeys& keys,
                             const BindingBufferContext& context,
                             const BindingPolicy& policy,
                             const HmacSha256Callback& hmac,
                             BindingVerificationResult& result) {
    result = BindingVerificationResult{};
    result.level = binding.level;

    if (binding.version != policy.teap_version) {
        return Status::failure(ErrorCode::InvalidCryptoBindingVersion,
                               "Crypto-Binding Version must be TEAP version 1");
    }
    if (binding.received_version != policy.expected_received_version) {
        return Status::failure(ErrorCode::CryptoBindingVersionMismatch,
                               "Crypto-Binding Received Version does not match negotiated version");
    }
    if (binding.subtype != static_cast<std::uint8_t>(policy.expected_subtype)) {
        return Status::failure(ErrorCode::CryptoBindingSubTypeMismatch,
                               "Crypto-Binding Sub-Type does not match expected request/response");
    }
    if (policy.strict_flags && binding.flags_raw > 0x03u) {
        return Status::failure(ErrorCode::CryptoBindingPolicy,
                               "Crypto-Binding Flags contains unsupported bits");
    }
    if (!binding_requirement_allows(policy.requirement, binding.level)) {
        return Status::failure(ErrorCode::CryptoBindingPolicy,
                               "Crypto-Binding Flags do not satisfy required EMSK/MSK level");
    }
    if (!expected_nonce.empty()) {
        if (expected_nonce.size() != CRYPTO_BINDING_NONCE_LENGTH) {
            return Status::failure(ErrorCode::InvalidArgument, "expected nonce length is invalid");
        }
        if (!constant_time_equal(ByteView(binding.nonce), expected_nonce)) {
            return Status::failure(ErrorCode::NonceMismatch,
                                   "Crypto-Binding Nonce does not match pending challenge");
        }
    }

    const Bytes buffer = build_compound_mac_buffer(binding.raw_tlv, context);
    const ByteView buffer_view(buffer);
    bool emsk_ok = true;
    bool msk_ok = true;

    if (binding.level == BindingLevel::Emsk || binding.level == BindingLevel::EmskAndMsk) {
        result.computed_emsk_mac =
            compute_compound_mac(ByteView(keys.emsk_cmk), buffer_view, hmac);
        result.emsk_verified =
            constant_time_equal(ByteView(result.computed_emsk_mac), ByteView(binding.emsk_mac));
        emsk_ok = result.emsk_verified;
    }
    if (binding.level == BindingLevel::ZeroMsk || binding.level == BindingLevel::Msk ||
        binding.level == BindingLevel::EmskAndMsk) {
        result.computed_msk_mac =
            compute_compound_mac(ByteView(keys.msk_cmk), buffer_view, hmac);
        result.msk_verified =
            constant_time_equal(ByteView(result.computed_msk_mac), ByteView(binding.msk_mac));
        msk_ok = result.msk_verified;
    }

    if (!emsk_ok || !msk_ok) {
        return Status::failure(ErrorCode::MacMismatch,
                               "EMSK/MSK Compound MAC verification failed");
    }
    return Status::success();
}

Status build_crypto_binding_tlv(const CryptoBindingBuildParams& params,
                                 TlvRecord& output) {
    if (params.keys == nullptr) {
        return Status::failure(ErrorCode::InvalidArgument, "CompoundKeys must be provided");
    }
    if (params.version != TEAP_VERSION_1 || params.received_version != TEAP_VERSION_1) {
        return Status::failure(ErrorCode::InvalidCryptoBindingVersion,
                               "this library only builds TEAP version 1 bindings");
    }

    Bytes value(CB_VALUE_LENGTH, 0);
    value[CB_VERSION_OFFSET] = params.version;
    value[CB_RECEIVED_VERSION_OFFSET] = params.received_version;
    value[CB_SUBTYPE_OFFSET] = static_cast<Byte>(params.subtype);
    value[CB_FLAGS_OFFSET] = static_cast<Byte>(params.level);
    std::memcpy(value.data() + CB_NONCE_OFFSET, params.nonce.data(),
                CRYPTO_BINDING_NONCE_LENGTH);

    Bytes tlv = encode_tlv(static_cast<std::uint16_t>(TlvType::CryptoBinding), value, true);
    const Bytes buffer = build_compound_mac_buffer(tlv, params.context);
    const HmacSha256Callback& hmac = params.hmac;

    if (params.level == BindingLevel::Emsk || params.level == BindingLevel::EmskAndMsk) {
        const auto mac = compute_compound_mac(ByteView(params.keys->emsk_cmk),
                                              ByteView(buffer), hmac);
        copy_mac_to_tlv(tlv, CB_RAW_EMSK_MAC_OFFSET, mac);
    }
    if (params.level == BindingLevel::ZeroMsk || params.level == BindingLevel::Msk ||
        params.level == BindingLevel::EmskAndMsk) {
        const auto mac = compute_compound_mac(ByteView(params.keys->msk_cmk),
                                              ByteView(buffer), hmac);
        copy_mac_to_tlv(tlv, CB_RAW_MSK_MAC_OFFSET, mac);
    }

    TlvMessage message;
    Status status = parse_tlv_stream(tlv, message);
    if (!status.ok()) {
        return status;
    }
    if (message.tlvs.size() != 1) {
        return Status::failure(ErrorCode::InvalidCryptoBindingLength,
                               "generated Crypto-Binding TLV is not a single TLV");
    }
    output = std::move(message.tlvs.front());
    return Status::success();
}

} // namespace teap
