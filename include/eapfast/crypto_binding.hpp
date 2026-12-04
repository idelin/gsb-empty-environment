#pragma once

#include "eapfast/types.hpp"

#include <cstdint>
#include <memory>

namespace eapfast {

constexpr std::size_t eap_fast_simck_size = 40;
constexpr std::size_t eap_fast_cmk_size = 20;
constexpr std::size_t crypto_binding_nonce_size = 32;
constexpr std::size_t crypto_binding_tlv_size = 60;

struct CompoundKeys {
    Bytes simck;
    Bytes cmk;
};

// S-IMCK[0] = session_key_seed. For each inner method:
//   IMCK[j] = T-PRF(S-IMCK[j-1], "Inner Methods Compound Keys", ISK[j], 60)
//   S-IMCK[j] = IMCK[j][0..39]
//   CMK[j]    = IMCK[j][40..59]
CompoundKeys derive_compound_keys(ByteSpan session_key_seed,
                                   const std::vector<Bytes>& inner_msks);

Bytes make_crypto_binding_response(ByteSpan request_tlv, ByteSpan cmk);

class CryptoBindingServer {
public:
    // session_id is the EAP Session-Id. It is retained as the identity of the
    // outer tunnel and is mixed into the deterministic challenge derivation.
    CryptoBindingServer(Bytes session_id, Bytes session_key_seed,
                        std::uint8_t peer_version = 1);
    ~CryptoBindingServer();

    CryptoBindingServer(const CryptoBindingServer&) = delete;
    CryptoBindingServer& operator=(const CryptoBindingServer&) = delete;
    CryptoBindingServer(CryptoBindingServer&&) noexcept;
    CryptoBindingServer& operator=(CryptoBindingServer&&) noexcept;

    // Derives S-IMCK/CMK and emits a mandatory Crypto-Binding Request TLV.
    // Must be called exactly once.
    Bytes begin(const std::vector<Bytes>& inner_msks);

    // Parses a protected TLV payload and validates the single Crypto-Binding
    // Response before any result is accepted. The pending nonce is consumed
    // exactly once, so a replay is rejected.
    void verify_response(ByteSpan protected_tlv_payload);

    bool is_verified() const noexcept;
    const Bytes& session_id() const noexcept;
    const CompoundKeys& keys() const noexcept;
    const Bytes& request_tlv() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace eapfast
