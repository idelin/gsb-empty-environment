#include "zrtp/key_derivation.hpp"

#include <algorithm>
#include <exception>

#include "zrtp/auth.hpp"

namespace zrtp {

namespace {

Result<Digest> safe_hmac(const CryptoCallbacks& crypto, ByteView key,
                         ByteView data) {
    if (!crypto.hmac_sha256) {
        return Result<Digest>::failure(ErrorCode::CryptoFailure,
                                       "HMAC-SHA256 callback is not installed");
    }
    try {
        return Result<Digest>::success(crypto.hmac_sha256(key, data));
    } catch (const std::exception& error) {
        return Result<Digest>::failure(
            ErrorCode::CryptoFailure,
            std::string("HMAC-SHA256 callback threw: ") + error.what());
    } catch (...) {
        return Result<Digest>::failure(
            ErrorCode::CryptoFailure,
            "HMAC-SHA256 callback threw an unknown exception");
    }
}

void append_length_and_bytes(Bytes& out, ByteView bytes) {
    append_be32(out, static_cast<std::uint32_t>(bytes.size()));
    append_bytes(out, bytes);
}

Bytes build_kdf_context(const KdfContext& context) {
    Bytes context_bytes;
    context_bytes.reserve(12 + 12 + context.total_hash.size());
    append_bytes(context_bytes, context.initiator_zid);
    append_bytes(context_bytes, context.responder_zid);
    append_bytes(context_bytes, context.total_hash);
    return context_bytes;
}

}  // namespace

Result<Digest> compute_total_hash(const CryptoCallbacks& crypto,
                                  ByteView responder_hello,
                                  ByteView commit,
                                  ByteView dhpart1,
                                  ByteView dhpart2) {
    Bytes joined;
    joined.reserve(responder_hello.size() + commit.size() + dhpart1.size() +
                   dhpart2.size());
    append_bytes(joined, responder_hello);
    append_bytes(joined, commit);
    append_bytes(joined, dhpart1);
    append_bytes(joined, dhpart2);
    return hash_sha256(crypto, joined);
}

Result<Digest> compute_hvi(const CryptoCallbacks& crypto,
                           ByteView initiator_dhpart2,
                           ByteView responder_hello) {
    Bytes joined;
    joined.reserve(initiator_dhpart2.size() + responder_hello.size());
    append_bytes(joined, initiator_dhpart2);
    append_bytes(joined, responder_hello);
    return hash_sha256(crypto, joined);
}

Result<Digest> compute_s0(const CryptoCallbacks& crypto,
                         ByteView dh_result,
                         const Zid& initiator_zid,
                         const Zid& responder_zid,
                         const Digest& total_hash,
                         ByteView s1, ByteView s2, ByteView s3) {
    if (dh_result.empty()) {
        return Result<Digest>::failure(ErrorCode::KeysUnavailable,
                                       "DHResult is empty");
    }
    Bytes input;
    input.reserve(4 + dh_result.size() + 13 + 12 + 12 + total_hash.size() +
                  3 * 4 + s1.size() + s2.size() + s3.size());
    append_be32(input, 1);
    append_bytes(input, dh_result);
    constexpr char kKdfAlgorithm[] = "ZRTP-HMAC-KDF";
    const std::string algorithm_label(kKdfAlgorithm);
    append_bytes(input, ByteView(algorithm_label));
    append_bytes(input, initiator_zid);
    append_bytes(input, responder_zid);
    append_bytes(input, total_hash);
    append_length_and_bytes(input, s1);
    append_length_and_bytes(input, s2);
    append_length_and_bytes(input, s3);
    return hash_sha256(crypto, input);
}

Result<Bytes> zrtp_kdf(const CryptoCallbacks& crypto, ByteView ki,
                       const std::string& label, ByteView context,
                       std::size_t output_bits) {
    if (ki.empty()) {
        return Result<Bytes>::failure(ErrorCode::KeysUnavailable,
                                      "KDF key is empty");
    }
    if (label.empty() ||
        std::any_of(label.begin(), label.end(),
                    [](char value) { return value == '\0'; })) {
        return Result<Bytes>::failure(
            ErrorCode::InvalidAlgorithm,
            "KDF label must be a nonempty string of nonzero octets");
    }
    if (output_bits == 0 || output_bits > 256) {
        return Result<Bytes>::failure(
            ErrorCode::InvalidAlgorithm,
            "SHA-256 KDF output length must be between 1 and 256 bits");
    }

    Bytes input;
    input.reserve(4 + label.size() + 1 + context.size() + 4);
    append_be32(input, 1);
    append_bytes(input, ByteView(label));
    input.push_back(0);
    append_bytes(input, context);
    append_be32(input, static_cast<std::uint32_t>(output_bits));

    auto digest = safe_hmac(crypto, ki, input);
    if (!digest) {
        return Result<Bytes>(digest.error());
    }
    const std::size_t output_bytes = (output_bits + 7u) / 8u;
    Bytes output(digest.value().begin(),
                 digest.value().begin() +
                     static_cast<std::ptrdiff_t>(output_bytes));
    if ((output_bits & 7u) != 0) {
        const std::uint8_t mask =
            static_cast<std::uint8_t>(0xFFu << (8u - (output_bits & 7u)));
        output.back() &= mask;
    }
    return Result<Bytes>::success(std::move(output));
}

std::uint32_t sas_word(const Digest& sas_hash) noexcept {
    return (static_cast<std::uint32_t>(sas_hash[0]) << 24) |
           (static_cast<std::uint32_t>(sas_hash[1]) << 16) |
           (static_cast<std::uint32_t>(sas_hash[2]) << 8) |
           static_cast<std::uint32_t>(sas_hash[3]);
}

namespace {

std::string encode_sas_with_alphabet(const Digest& sas_hash,
                                     const char* alphabet) {
    const std::uint32_t bits20 = sas_word(sas_hash) >> 12;
    std::string result;
    result.reserve(4);
    result.push_back(alphabet[(bits20 >> 15) & 0x1Fu]);
    result.push_back(alphabet[(bits20 >> 10) & 0x1Fu]);
    result.push_back(alphabet[(bits20 >> 5) & 0x1Fu]);
    result.push_back(alphabet[bits20 & 0x1Fu]);
    return result;
}

}  // namespace

std::string encode_sas_zbase32(const Digest& sas_hash) {
    static constexpr char kZBase32[] =
        "ybndrfg8ejkmcpqxot1uwisza345h769";
    return encode_sas_with_alphabet(sas_hash, kZBase32);
}

std::string encode_sas_rfc4648(const Digest& sas_hash) {
    static constexpr char kRfc4648[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";
    return encode_sas_with_alphabet(sas_hash, kRfc4648);
}

Result<DerivedKeys> derive_session_keys(const CryptoCallbacks& crypto,
                                        const Bytes& s0,
                                        const KdfContext& context,
                                        const DerivationOptions& options) {
    if (s0.empty()) {
        return Result<DerivedKeys>::failure(ErrorCode::KeysUnavailable,
                                            "s0 is empty");
    }
    if (options.sas_bits < 32 || options.sas_bits > 256 ||
        options.mac_key_bits == 0 || options.mac_key_bits > 256 ||
        options.zrtp_key_bits == 0 || options.zrtp_key_bits > 256) {
        return Result<DerivedKeys>::failure(
            ErrorCode::InvalidAlgorithm, "unsupported KDF output size");
    }

    const Bytes context_bytes = build_kdf_context(context);

    auto zrtp_i = zrtp_kdf(crypto, ByteView(s0), "Initiator ZRTP key",
                           context_bytes, options.zrtp_key_bits);
    if (!zrtp_i) return Result<DerivedKeys>(zrtp_i.error());
    auto zrtp_r = zrtp_kdf(crypto, ByteView(s0), "Responder ZRTP key",
                           context_bytes, options.zrtp_key_bits);
    if (!zrtp_r) return Result<DerivedKeys>(zrtp_r.error());
    auto mac_i = zrtp_kdf(crypto, ByteView(s0), "Initiator HMAC key",
                          context_bytes, options.mac_key_bits);
    if (!mac_i) return Result<DerivedKeys>(mac_i.error());
    auto mac_r = zrtp_kdf(crypto, ByteView(s0), "Responder HMAC key",
                          context_bytes, options.mac_key_bits);
    if (!mac_r) return Result<DerivedKeys>(mac_r.error());
    auto sas = zrtp_kdf(crypto, ByteView(s0), "SAS", context_bytes,
                        options.sas_bits);
    if (!sas) return Result<DerivedKeys>(sas.error());

    DerivedKeys result;
    result.zrtp_key_initiator = std::move(zrtp_i.value());
    result.zrtp_key_responder = std::move(zrtp_r.value());
    result.mac_key_initiator = std::move(mac_i.value());
    result.mac_key_responder = std::move(mac_r.value());
    const std::size_t sas_hash_bytes =
        std::min<std::size_t>(result.sas_hash.size(), sas.value().size());
    std::copy_n(sas.value().begin(), sas_hash_bytes,
                result.sas_hash.begin());
    result.sas_word = sas_word(result.sas_hash);
    result.sashash = result.sas_word;
    result.sas = encode_sas_zbase32(result.sas_hash);
    return Result<DerivedKeys>::success(std::move(result));
}

Result<Bytes> derive_retained_secret(const CryptoCallbacks& crypto,
                                     ByteView s0,
                                     const KdfContext& context,
                                     std::size_t output_bits) {
    if (s0.empty()) {
        return Result<Bytes>::failure(ErrorCode::KeysUnavailable,
                                      "s0 is empty");
    }
    return zrtp_kdf(crypto, s0, "retained secret", build_kdf_context(context),
                    output_bits);
}

}  // namespace zrtp
