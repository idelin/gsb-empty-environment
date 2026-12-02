#pragma once

// Test-only builders for canonical DLMS/COSEM wire messages. They produce
// the same BER/A-XDR layouts the library is expected to accept and use the
// real AES-128-GCM test backend for protected frames and HLS tokens.

#include "aes_gcm128.hpp"

#include "dlms/constants.hpp"
#include "dlms/security.hpp"

namespace wire {

using namespace dlms;

// Tiny append accumulator so builder code can use `content += bytes`.
struct ByteAccum {
    Bytes data;

    ByteAccum& operator+=(const Bytes& other) {
        data.insert(data.end(), other.begin(), other.end());
        return *this;
    }

    ByteAccum& operator+=(std::uint8_t byte) {
        data.push_back(byte);
        return *this;
    }

    operator const Bytes&() const { return data; }
};

inline Bytes ber_length(std::size_t length) {
    Bytes out;
    if (length < 0x80) {
        out.push_back(static_cast<std::uint8_t>(length));
        return out;
    }
    std::uint8_t raw[8];
    std::size_t n = 0;
    std::size_t value = length;
    do {
        raw[n++] = static_cast<std::uint8_t>(value & 0xFF);
        value >>= 8;
    } while (value != 0 && n < 8);
    out.push_back(static_cast<std::uint8_t>(0x80 | n));
    for (std::size_t i = n; i > 0; --i) out.push_back(raw[i - 1]);
    return out;
}

inline Bytes ber_tlv(std::uint8_t tag, ByteView content) {
    Bytes out;
    out.push_back(tag);
    Bytes len = ber_length(content.size());
    out.insert(out.end(), len.begin(), len.end());
    out.insert(out.end(), content.begin(), content.end());
    return out;
}

inline Bytes ber_tlv(std::uint8_t tag, const Bytes& content) {
    return ber_tlv(tag, ByteView(content));
}

inline Bytes oid_tlv(const std::string& dotted) {
    auto oid = ber::Oid::from_dotted(dotted);
    return oid.value().encode_tlv();
}

inline Bytes octet_string_tlv(ByteView value) {
    Bytes content(value.begin(), value.end());
    return ber_tlv(0x04, content);
}

inline Bytes context_explicit(std::uint8_t context_tag, const Bytes& inner_tlv) {
    return ber_tlv(context_tag, inner_tlv);
}

inline Bytes axdr_octet_string(ByteView value) {
    Bytes out;
    out.push_back(constants::kAxdrOctetString);
    Bytes len = ber_length(value.size());
    out.insert(out.end(), len.begin(), len.end());
    out.insert(out.end(), value.begin(), value.end());
    return out;
}

// Deterministic pseudo-random bytes (fixed seed -> reproducible vectors).
inline Bytes random_bytes(std::uint32_t seed, std::size_t count) {
    Bytes out;
    out.reserve(count);
    std::uint32_t state = seed ? seed : 0x12345678u;
    for (std::size_t i = 0; i < count; ++i) {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        out.push_back(static_cast<std::uint8_t>((state >> 16) & 0xFF));
    }
    return out;
}

struct AarqSpec {
    Bytes client_title = random_bytes(0x11, 8);
    Bytes server_title = random_bytes(0x22, 8);
    Bytes ctos = random_bytes(0x33, 16);
    std::string app_oid = constants::kOidLnWithCiphering;
    std::string mechanism_oid = constants::kOidHlsGmacMechanism5;
    bool include_called_title = true;
    bool include_calling_title = true;
    // When true, titles/challenge are wrapped in universal OCTET STRING TLVs
    // (the common DLMS encoder style); false emits IMPLICIT raw content.
    bool explicit_wrappers = true;
};

inline Bytes build_aarq(const AarqSpec& spec) {
    ByteAccum content;
    content += context_explicit(0xA1, oid_tlv(spec.app_oid));
    content += context_explicit(0xA2, oid_tlv(spec.mechanism_oid));

    if (spec.include_calling_title) {
        if (spec.explicit_wrappers) {
            content += context_explicit(0xA4, octet_string_tlv(spec.client_title));
        } else {
            content += ber_tlv(0x84, spec.client_title);  // [4] IMPLICIT raw OCTET STRING
        }
    }
    if (spec.include_called_title) {
        if (spec.explicit_wrappers) {
            content += context_explicit(0xA8, octet_string_tlv(spec.server_title));
        } else {
            content += ber_tlv(0x88, spec.server_title);
        }
    }

    if (!spec.ctos.empty()) {
        if (spec.explicit_wrappers) {
            content += context_explicit(0xA3, octet_string_tlv(spec.ctos));
        } else {
            content += ber_tlv(0x83, spec.ctos);
        }
    }
    return ber_tlv(constants::kAarqTag, content);
}

struct AareSpec {
    Bytes server_title = random_bytes(0x22, 8);
    Bytes stoc = random_bytes(0x44, 16);
    std::string app_oid = constants::kOidLnWithCiphering;
    std::string mechanism_oid = constants::kOidHlsGmacMechanism5;
    std::uint64_t result = 0;
    bool explicit_wrappers = true;
};

inline Bytes build_aare(const AareSpec& spec) {
    ByteAccum content;
    content += context_explicit(0xA1, oid_tlv(spec.app_oid));
    // [2] AssociationResult: explicit INTEGER wrapping by default.
    Bytes result_bytes;
    std::uint64_t v = spec.result;
    do {
        result_bytes.insert(result_bytes.begin(), static_cast<std::uint8_t>(v & 0xFF));
        v >>= 8;
    } while (v != 0);
    if (result_bytes.empty()) result_bytes.push_back(0x00);
    if (spec.explicit_wrappers) {
        content += context_explicit(0xA2, ber_tlv(0x02, result_bytes));
    } else {
        content += ber_tlv(0x82, result_bytes);
    }
    if (spec.explicit_wrappers) {
        content += context_explicit(0xA4, octet_string_tlv(spec.server_title));
    } else {
        content += ber_tlv(0x84, spec.server_title);
    }
    content += context_explicit(0xA9, oid_tlv(spec.mechanism_oid));
    if (!spec.stoc.empty()) {
        if (spec.explicit_wrappers) {
            content += context_explicit(0xAA, octet_string_tlv(spec.stoc));
        } else {
            content += ber_tlv(0x8A, spec.stoc);
        }
    }
    return ber_tlv(constants::kAareTag, content);
}

// Builds the 17-byte HLS response token SC || IC || T with
// T = AES-GMAC(AK, IV=SenderTitle||IC, AAD=SC||AK||challenge).
inline Bytes build_hls_token(std::uint8_t sc, std::uint32_t ic, ByteView ak,
                             ByteView sender_title, ByteView challenge,
                             const testcrypto::AesGcm128& crypto) {
    Bytes iv = build_gcm_iv(sender_title, ic).value();
    Bytes aad;
    aad.push_back(sc);
    aad.insert(aad.end(), ak.begin(), ak.end());
    aad.insert(aad.end(), challenge.begin(), challenge.end());
    Bytes tag;
    crypto.seal(ak, iv, ByteView(aad), ByteView{}, tag);
    Bytes token;
    token.push_back(sc);
    write_be32(token, ic);
    token.insert(token.end(), tag.begin(), tag.end());
    return token;
}

inline Bytes build_action_request(std::uint8_t invoke_id, std::uint16_t class_id,
                                  const std::uint8_t obis[6], std::uint8_t method_id,
                                  ByteView parameter_data) {
    Bytes content;
    content.push_back(invoke_id);
    write_be16(content, class_id);
    content.insert(content.end(), obis, obis + 6);
    content.push_back(method_id);
    content.insert(content.end(), parameter_data.begin(), parameter_data.end());
    return ber_tlv(constants::kActionRequestTag, content);
}

inline Bytes build_action_response(std::uint8_t invoke_id, std::uint8_t result,
                                   ByteView parameter_data) {
    Bytes content;
    content.push_back(invoke_id);
    content.push_back(result);
    content.insert(content.end(), parameter_data.begin(), parameter_data.end());
    return ber_tlv(constants::kActionResponseTag, content);
}

struct GloFrameSpec {
    std::uint8_t tag = constants::kGloActionRequest;
    std::uint8_t sc = 0x30;  // suite 0 | authentication 0x10 | encryption 0x20
    std::uint32_t ic = 1;
    ByteView sender_title;
    ByteView gcm_key;   // EK for frame payload
    ByteView aad;       // usually build_gcm_aad(sc, AK)
    ByteView plaintext; // inner APDU
    const testcrypto::AesGcm128* crypto = nullptr;
};

inline Bytes build_glo_frame(const GloFrameSpec& spec) {
    Bytes iv = build_gcm_iv(spec.sender_title, spec.ic).value();
    Bytes tag;
    Bytes ciphertext = spec.crypto->seal(spec.gcm_key, iv, spec.aad, spec.plaintext, tag);
    Bytes content;
    content.push_back(spec.sc);
    write_be32(content, spec.ic);
    content.insert(content.end(), ciphertext.begin(), ciphertext.end());
    content.insert(content.end(), tag.begin(), tag.end());
    return ber_tlv(spec.tag, content);
}

// Convenience: full Pass 3 message (glo_actionRequest wrapping the
// reply_to_HLS_authentication action with the f(StoC) token parameter).
inline Bytes build_pass3_frame(const Bytes& client_title, const Bytes& ak,
                               const Bytes& ek, const Bytes& stoc,
                               std::uint32_t ic,
                               const testcrypto::AesGcm128& crypto,
                               std::uint8_t sc = 0x30, std::uint8_t invoke = 0x01) {
    Bytes token = build_hls_token(sc, ic, ak, client_title, stoc, crypto);
    Bytes param = axdr_octet_string(token);
    Bytes inner = build_action_request(invoke, constants::kClassIdAssociationLn,
                                       constants::kObisAssociationLn,
                                       constants::kMethodReplyToHlsAuthentication, param);
    Bytes aad = build_gcm_aad(sc, ak);
    GloFrameSpec spec;
    spec.tag = constants::kGloActionRequest;
    spec.sc = sc;
    spec.ic = ic;
    spec.sender_title = ByteView(client_title);
    spec.gcm_key = ByteView(ek);
    spec.aad = ByteView(aad);
    spec.plaintext = ByteView(inner);
    spec.crypto = &crypto;
    return build_glo_frame(spec);
}

inline Bytes build_pass4_frame(const Bytes& server_title, const Bytes& ak,
                               const Bytes& ek, const Bytes& ctos,
                               std::uint32_t ic,
                               const testcrypto::AesGcm128& crypto,
                               std::uint8_t sc = 0x30, std::uint8_t invoke = 0x01) {
    Bytes token = build_hls_token(sc, ic, ak, server_title, ctos, crypto);
    Bytes param = axdr_octet_string(token);
    Bytes inner = build_action_response(invoke, 0x00, param);
    Bytes aad = build_gcm_aad(sc, ak);
    GloFrameSpec spec;
    spec.tag = constants::kGloActionResponse;
    spec.sc = sc;
    spec.ic = ic;
    spec.sender_title = ByteView(server_title);
    spec.gcm_key = ByteView(ek);
    spec.aad = ByteView(aad);
    spec.plaintext = ByteView(inner);
    spec.crypto = &crypto;
    return build_glo_frame(spec);
}

// A protected breaker disconnect action (class 70 / 0.0.96.3.10.255 /
// method 1) wrapped in glo_actionRequest. Parameter is a boolean (true =
// disconnect requested) encoded as A-XDR boolean.
inline Bytes build_breaker_action_frame(const Bytes& client_title, const Bytes& ak,
                                        const Bytes& ek, std::uint32_t ic,
                                        const testcrypto::AesGcm128& crypto,
                                        bool disconnect = true,
                                        std::uint8_t sc = 0x30,
                                        std::uint8_t invoke = 0x02,
                                        std::uint8_t method_id =
                                            constants::kMethodRemoteDisconnect) {
    Bytes param;
    param.push_back(constants::kAxdrBoolean);
    param.push_back(disconnect ? 0x01 : 0x00);
    Bytes inner = build_action_request(invoke, constants::kClassIdDisconnectControl,
                                       constants::kObisDisconnectControl,
                                       method_id, param);
    Bytes aad = build_gcm_aad(sc, ak);
    GloFrameSpec spec;
    spec.tag = constants::kGloActionRequest;
    spec.sc = sc;
    spec.ic = ic;
    spec.sender_title = ByteView(client_title);
    spec.gcm_key = ByteView(ek);
    spec.aad = ByteView(aad);
    spec.plaintext = ByteView(inner);
    spec.crypto = &crypto;
    return build_glo_frame(spec);
}

}  // namespace wire
