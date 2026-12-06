#pragma once

#include "hdcp23/messages.hpp"

namespace hdcp23 {

struct KdMaterial {
    Key128 dkey0{};
    Key128 dkey1{};
    Hmac256 kd{};
};

// HDCP 2.x Section 2.7 key derivation block:
//   K'      = km XOR (0^64 || r_n)
//   C(ctr)  = r_tx || (r_rx with its least-significant byte XOR ctr)
//   dkey_ctr = AES-128-CTR/K(K', C(ctr))[0:16]
// For kd, r_n is all zero and ctr is 0 or 1. For dkey2, r_n is LC_Init's
// random value and ctr is 2.
Key128 derive_dkey(const Key128& km, const Random64& r_tx, const Random64& r_rx,
                   const Random64& r_n, std::uint8_t ctr);

KdMaterial derive_kd(const Key128& km, const Random64& r_tx, const Random64& r_rx);

Key128 derive_dkey2(const Key128& km, const Random64& r_tx, const Random64& r_rx,
                   const Random64& r_n);

// This engine's authenticated H' binding covers every AKE capability/random
// field named by the task: r_tx || r_rx || TxCaps || RxCaps.
Hmac256 compute_h_prime(std::uint64_t r_tx, std::uint64_t r_rx,
                        const Capabilities& tx_caps, const Capabilities& rx_caps,
                        const Hmac256& kd);

Hmac256 compute_l_prime(const Hmac256& kd, const Random64& r_n);

// HDCP SKE mask: E_ks = ks XOR (dkey2 XOR (0^64 || r_rx)).
Key128 apply_ske_key_mask(const Key128& dkey2, const Random64& r_rx, const Key128& ks);

Key128 encrypt_session_key(const Key128& dkey2, const Random64& r_rx, const Key128& ks);
Key128 decrypt_session_key(const Key128& dkey2, const Random64& r_rx, const Key128& e_ks);

}  // namespace hdcp23
