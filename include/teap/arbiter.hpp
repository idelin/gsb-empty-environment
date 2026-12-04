#pragma once

#include "teap/crypto_binding.hpp"
#include "teap/tlv.hpp"

#include <array>
#include <cstdint>
#include <vector>

namespace teap {

struct ArbiterConfig {
    BindingPolicy binding{};
    std::size_t max_rounds = 16;
    bool require_intermediate_result_success = true;
};

struct SessionOuterContext {
    Bytes seed_s_imck0;
    Bytes server_outer_tlvs;
    Bytes peer_outer_tlvs;
    std::uint8_t negotiated_version = TEAP_VERSION_1;
    std::uint8_t first_eap_type = EAP_TYPE_TEAP;
    HmacSha256Callback hmac;
};

struct RoundChallenge {
    std::uint32_t round_index = 0;
    std::array<Byte, CRYPTO_BINDING_NONCE_LENGTH> nonce{};
    CompoundKeys keys;
    Bytes server_tlv_stream;
    TlvRecord server_crypto_binding;
};

struct PeerArbitrationDecision {
    std::uint32_t round_index = 0;
    std::uint32_t completed_rounds = 0;
    bool round_completed = false;
    bool terminal_success = false;
    bool terminal_failure = false;
    ResultStatus peer_result = ResultStatus::Success;
    BindingVerificationResult binding;
};

class TeapArbiter {
public:
    TeapArbiter(SessionOuterContext context, ArbiterConfig config = {});

    Status begin_round(const RoundKeyMaterial& keys, ByteView nonce,
                       RoundChallenge& challenge);

    Status process_peer_tlv_stream(ByteView tlv_stream,
                                   PeerArbitrationDecision& decision);
    Status process_peer_message(const TlvMessage& message,
                                PeerArbitrationDecision& decision);

    std::uint32_t completed_rounds() const noexcept { return completed_rounds_; }
    bool pending_round() const noexcept { return pending_; }
    bool session_complete() const noexcept { return session_complete_; }
    bool failed() const noexcept { return failed_; }

    void reset();

private:
    BindingBufferContext binding_context() const;
    bool nonce_used(const std::array<Byte, CRYPTO_BINDING_NONCE_LENGTH>& nonce) const;
    void fail() noexcept { failed_ = true; }

    SessionOuterContext outer_;
    ArbiterConfig config_;
    CompoundKeyDeriver deriver_;
    std::uint32_t completed_rounds_ = 0;
    bool pending_ = false;
    std::uint32_t pending_round_ = 0;
    std::array<Byte, CRYPTO_BINDING_NONCE_LENGTH> pending_nonce_{};
    CompoundKeys pending_keys_{};
    std::vector<std::array<Byte, CRYPTO_BINDING_NONCE_LENGTH>> used_nonces_;
    bool session_complete_ = false;
    bool failed_ = false;
};

} // namespace teap
