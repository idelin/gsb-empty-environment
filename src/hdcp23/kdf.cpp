#include "hdcp23/kdf.hpp"

#include <algorithm>

#include "hdcp23/aes128.hpp"
#include "hdcp23/hmac.hpp"

namespace hdcp23 {

Key128 derive_dkey(const Key128& km, const Random64& r_tx, const Random64& r_rx,
                   const Random64& r_n, std::uint8_t ctr) {
    Key128 derivation_key = km;
    for (std::size_t i = 0; i < kRandom64Length; ++i) {
        derivation_key[kRandom64Length + i] ^= r_n[i];
    }

    AesBlock counter{};
    for (std::size_t i = 0; i < kRandom64Length; ++i) {
        counter[i] = r_tx[i];
        counter[kRandom64Length + i] = r_rx[i];
    }
    counter[15] = static_cast<std::uint8_t>(counter[15] ^ ctr);

    const ByteVector zero_block(kDkeyLength, 0);
    const ByteVector derived = aes128_ctr(derivation_key, counter, zero_block);
    Key128 dkey{};
    std::copy(derived.begin(), derived.end(), dkey.begin());
    return dkey;
}

KdMaterial derive_kd(const Key128& km, const Random64& r_tx, const Random64& r_rx) {
    const Random64 zero_rn{};
    KdMaterial material;
    material.dkey0 = derive_dkey(km, r_tx, r_rx, zero_rn, 0);
    material.dkey1 = derive_dkey(km, r_tx, r_rx, zero_rn, 1);

    for (std::size_t i = 0; i < kDkeyLength; ++i) {
        material.kd[i] = material.dkey0[i];
        material.kd[kDkeyLength + i] = material.dkey1[i];
    }
    return material;
}

Key128 derive_dkey2(const Key128& km, const Random64& r_tx, const Random64& r_rx,
                   const Random64& r_n) {
    return derive_dkey(km, r_tx, r_rx, r_n, 2);
}

Hmac256 compute_h_prime(std::uint64_t r_tx, std::uint64_t r_rx,
                        const Capabilities& tx_caps, const Capabilities& rx_caps,
                        const Hmac256& kd) {
    ByteVector message;
    message.reserve(8 + 8 + kCapsLength + kCapsLength);
    ByteWriter writer;
    writer.write_u64_be(r_tx);
    writer.write_u64_be(r_rx);
    writer.write_fixed(tx_caps);
    writer.write_fixed(rx_caps);
    message = writer.take();
    return hmac_sha256(kd, message);
}

Hmac256 compute_l_prime(const Hmac256& kd, const Random64& r_n) {
    return hmac_sha256(kd.data(), kd.size(), r_n.data(), r_n.size());
}

Key128 apply_ske_key_mask(const Key128& dkey2, const Random64& r_rx, const Key128& ks) {
    Key128 mask = dkey2;
    for (std::size_t i = 0; i < kRandom64Length; ++i) {
        mask[kRandom64Length + i] ^= r_rx[i];
    }
    Key128 output{};
    for (std::size_t i = 0; i < kSessionKeyLength; ++i) {
        output[i] = static_cast<std::uint8_t>(ks[i] ^ mask[i]);
    }
    return output;
}

Key128 encrypt_session_key(const Key128& dkey2, const Random64& r_rx, const Key128& ks) {
    return apply_ske_key_mask(dkey2, r_rx, ks);
}

Key128 decrypt_session_key(const Key128& dkey2, const Random64& r_rx, const Key128& e_ks) {
    return apply_ske_key_mask(dkey2, r_rx, e_ks);
}

}  // namespace hdcp23
