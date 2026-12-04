#pragma once

#include "eapfast/crypto_binding.hpp"
#include "eapfast/pac.hpp"

#include <cstdint>
#include <memory>

namespace eapfast {

enum class SessionState {
    start,
    tunnel_established,
    awaiting_crypto_binding,
    authenticated,
    failed
};

class EapFastServerSession {
public:
    EapFastServerSession(const PacServer& pac_server,
                         ByteSpan expected_authority_id, std::uint32_t now_unix);
    ~EapFastServerSession();

    EapFastServerSession(const EapFastServerSession&) = delete;
    EapFastServerSession& operator=(const EapFastServerSession&) = delete;

    // Establishes the EAP-FAST Phase 1 tunnel state. The TLS tunnel must
    // supply its 40-byte session_key_seed and the two 32-byte randoms.
    void establish_tunnel(ByteSpan pac_opaque, ByteSpan session_key_seed,
                          ByteSpan client_random, ByteSpan server_random);

    // Completes one or more inner methods and returns the Crypto-Binding
    // Request TLV. Calling this before Phase 1, or calling it twice, fails.
    Bytes inner_authentication_success(const std::vector<Bytes>& inner_msks);

    // The only transition to SessionState::authenticated. The protected TLV
    // payload must contain a valid Crypto-Binding Response; a Result-only
    // payload cannot authenticate the session.
    void complete_with_crypto_binding(ByteSpan protected_tlv_payload);

    SessionState state() const noexcept;
    bool is_authenticated() const noexcept;
    const Bytes& session_id() const noexcept;
    const PacCredential& credential() const;
    const CompoundKeys& compound_keys() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace eapfast
