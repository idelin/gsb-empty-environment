#ifndef ZRTP_KEY_DERIVATION_HPP
#define ZRTP_KEY_DERIVATION_HPP

#include <cstdint>
#include <string>
#include <vector>

#include "bytes.hpp"
#include "crypto.hpp"
#include "error.hpp"

namespace zrtp {

struct KdfContext {
    Zid initiator_zid{};
    Zid responder_zid{};
    Digest total_hash{};
};

struct DerivationOptions {
    // RFC 6189 uses the negotiated cipher key length for zrtpkey and the
    // negotiated hash length for mackey. AES-128 and SHA-256 are the defaults.
    std::size_t zrtp_key_bits = 128;
    std::size_t mac_key_bits = 256;
    std::size_t sas_bits = 256;
};

struct DerivedKeys {
    Bytes zrtp_key_initiator;
    Bytes zrtp_key_responder;
    Bytes mac_key_initiator;
    Bytes mac_key_responder;
    Digest sas_hash{};
    std::uint32_t sas_word = 0;
    std::uint32_t sashash = 0;
    std::string sas;

    const Bytes& zrtpkeyi() const noexcept { return zrtp_key_initiator; }
    const Bytes& zrtpkeyr() const noexcept { return zrtp_key_responder; }
    const Bytes& mackeyi() const noexcept { return mac_key_initiator; }
    const Bytes& mackeyr() const noexcept { return mac_key_responder; }
};

Result<Digest> compute_total_hash(const CryptoCallbacks& crypto,
                                  ByteView responder_hello,
                                  ByteView commit,
                                  ByteView dhpart1,
                                  ByteView dhpart2);

Result<Digest> compute_hvi(const CryptoCallbacks& crypto,
                           ByteView initiator_dhpart2,
                           ByteView responder_hello);

Result<Digest> compute_s0(const CryptoCallbacks& crypto,
                         ByteView dh_result,
                         const Zid& initiator_zid,
                         const Zid& responder_zid,
                         const Digest& total_hash,
                         ByteView s1 = ByteView(),
                         ByteView s2 = ByteView(),
                         ByteView s3 = ByteView());

// KDF(KI, Label, Context, L) = HMAC(KI, 1 || Label || 0x00 || Context || L)
// where 1 and L are 32-bit big-endian integers. L is measured in bits.
Result<Bytes> zrtp_kdf(const CryptoCallbacks& crypto, ByteView ki,
                       const std::string& label, ByteView context,
                       std::size_t output_bits);

Result<DerivedKeys> derive_session_keys(const CryptoCallbacks& crypto,
                                        const Bytes& s0,
                                        const KdfContext& context,
                                        const DerivationOptions& options = {});

Result<Bytes> derive_retained_secret(const CryptoCallbacks& crypto,
                                     ByteView s0,
                                     const KdfContext& context,
                                     std::size_t output_bits = 256);

// RFC 6189 B32 SAS: 20 most significant bits, five bits per character,
// rendered with the z-base-32 alphabet used by ZRTP.
std::string encode_sas_zbase32(const Digest& sas_hash);
std::string encode_sas_rfc4648(const Digest& sas_hash);
std::uint32_t sas_word(const Digest& sas_hash) noexcept;

}  // namespace zrtp

#endif  // ZRTP_KEY_DERIVATION_HPP
