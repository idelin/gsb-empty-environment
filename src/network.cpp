#include "gsb/mesh/network.hpp"

#include <cstring>

namespace gsb::mesh {

namespace {

MeshStatus privacy_mask(const AesEcbCallback& aes,
                        const AesKey& privacy_key,
                        std::uint32_t iv_index,
                        ByteSpan encrypted_tail,
                        AesBlock& mask) {
    if (encrypted_tail.size() < 7) {
        return MeshStatus::PduTooShort;
    }

    AesBlock privacy_plaintext{};
    // Privacy Plaintext = 0x0000000000 || IV Index (big-endian) ||
    // PrivacyRandom (first seven encrypted octets).
    write_be32(privacy_plaintext.data() + 5, iv_index);
    std::memcpy(privacy_plaintext.data() + 9, encrypted_tail.data(), 7);
    return aes_ecb_block(aes, privacy_key, privacy_plaintext, mask);
}

} // namespace

MeshStatus resolve_packet_iv(Byte ivi,
                             const IvWindowPolicy& policy,
                             std::uint32_t& iv_pkt,
                             bool& previous_era) {
    const Byte current_ivi = static_cast<Byte>(policy.current_iv_index & 0x01u);
    if (ivi == current_ivi) {
        iv_pkt = policy.current_iv_index;
        previous_era = false;
        return MeshStatus::Ok;
    }

    if (!policy.accept_previous_iv || policy.current_iv_index == 0u) {
        return MeshStatus::IvIndexOutOfWindow;
    }

    const std::uint32_t previous = policy.current_iv_index - 1u;
    const Byte previous_ivi = static_cast<Byte>(previous & 0x01u);
    if (ivi != previous_ivi) {
        return MeshStatus::IvIndexOutOfWindow;
    }

    iv_pkt = previous;
    previous_era = true;
    return MeshStatus::Ok;
}

MeshStatus decode_network_pdu(const AesEcbCallback& aes,
                              ByteSpan pdu,
                              const NetKeyMaterial& material,
                              const IvWindowPolicy& iv_policy,
                              NetworkPduInfo& info) {
    if (!aes.valid()) {
        return MeshStatus::AesCallbackMissing;
    }
    if (pdu.size() < 14) {
        return MeshStatus::PduTooShort;
    }

    info = NetworkPduInfo{};
    info.ivi = static_cast<Byte>((pdu[0] >> 7) & 0x01u);
    info.nid = static_cast<Byte>(pdu[0] & 0x7Fu);

    if (info.nid != material.nid) {
        return MeshStatus::NidMismatch;
    }

    MeshStatus status = resolve_packet_iv(info.ivi, iv_policy, info.iv_index,
                                           info.previous_iv_era);
    if (status != MeshStatus::Ok) {
        return status;
    }

    AesBlock mask{};
    status = privacy_mask(aes, material.privacy_key, info.iv_index,
                          ByteSpan(pdu.data() + 7, 7), mask);
    if (status != MeshStatus::Ok) {
        return status;
    }

    info.deobfuscated_header.resize(6);
    for (std::size_t i = 0; i < 6; ++i) {
        info.deobfuscated_header[i] = static_cast<Byte>(pdu[1 + i] ^ mask[i]);
    }

    const Byte control_ttl = info.deobfuscated_header[0];
    info.ctl = (control_ttl & 0x80u) != 0;
    info.ttl = static_cast<Byte>(control_ttl & 0x7Fu);
    info.sequence = read_be24(info.deobfuscated_header.data() + 1);
    info.source = read_be16(info.deobfuscated_header.data() + 4);
    info.net_mic_length = info.ctl ? kNetMicLongSize : kNetMicShortSize;

    if (info.ttl > 127u) {
        return MeshStatus::TtlOutOfRange;
    }

    const std::size_t mic_length = info.net_mic_length;
    if (pdu.size() < 7 + mic_length + 2) {
        return MeshStatus::PduTooShort;
    }

    const std::size_t encrypted_length = pdu.size() - 7 - mic_length;
    ByteSpan ciphertext(pdu.data() + 7, encrypted_length);
    ByteSpan mic(pdu.data() + pdu.size() - mic_length, mic_length);

    Nonce13 nonce = make_network_nonce(info.ctl, info.ttl, info.sequence,
                                        info.source, info.iv_index);
    Bytes plaintext;
    status = ccm_open(aes, material.encryption_key, nonce, ciphertext,
                      ByteSpan{}, mic, plaintext);
    if (status == MeshStatus::MicMismatch) {
        return MeshStatus::NetMicMismatch;
    }
    if (status != MeshStatus::Ok) {
        return status;
    }

    if (plaintext.size() < 2) {
        return MeshStatus::BadLength;
    }

    info.network_plaintext = std::move(plaintext);
    info.destination = read_be16(info.network_plaintext.data());
    info.transport_pdu.assign(info.network_plaintext.begin() + 2,
                              info.network_plaintext.end());
    info.net_mic.assign(mic.begin(), mic.end());

    if (!is_valid_unicast_address(info.source)) {
        return MeshStatus::InvalidSourceAddress;
    }

    return MeshStatus::Ok;
}

MeshStatus seal_network_pdu(const AesEcbCallback& aes,
                            const NetKeyMaterial& material,
                            const NetworkSealFields& fields,
                            Bytes& pdu) {
    if (!aes.valid()) {
        return MeshStatus::AesCallbackMissing;
    }
    if (fields.ttl > 127u) {
        return MeshStatus::InvalidArgument;
    }

    const std::size_t mic_length = fields.ctl ? kNetMicLongSize : kNetMicShortSize;
    Bytes network_plaintext;
    network_plaintext.reserve(2 + fields.transport_pdu.size());
    Byte destination_bytes[2];
    write_be16(destination_bytes, fields.destination);
    network_plaintext.insert(network_plaintext.end(), destination_bytes,
                             destination_bytes + 2);
    network_plaintext.insert(network_plaintext.end(),
                             fields.transport_pdu.begin(),
                             fields.transport_pdu.end());

    Nonce13 nonce = make_network_nonce(fields.ctl, fields.ttl, fields.sequence,
                                       fields.source, fields.iv_index);
    Bytes ciphertext;
    Bytes mic;
    MeshStatus status = ccm_seal(aes, material.encryption_key, nonce,
                                 ByteSpan(network_plaintext), ByteSpan{},
                                 mic_length, ciphertext, mic);
    if (status != MeshStatus::Ok) {
        return status;
    }

    pdu.assign(7 + ciphertext.size() + mic.size(), 0x00);
    pdu[0] = static_cast<Byte>(((fields.iv_index & 0x01u) << 7) |
                               (material.nid & 0x7Fu));
    pdu[1] = static_cast<Byte>((fields.ctl ? 0x80u : 0x00u) |
                              (fields.ttl & 0x7Fu));
    write_be24(pdu.data() + 2, fields.sequence & 0xFFFFFFu);
    write_be16(pdu.data() + 5, fields.source);

    std::memcpy(pdu.data() + 7, ciphertext.data(), ciphertext.size());
    std::memcpy(pdu.data() + 7 + ciphertext.size(), mic.data(), mic.size());

    if (pdu.size() < 14) {
        return MeshStatus::BadLength;
    }

    AesBlock mask{};
    status = privacy_mask(aes, material.privacy_key, fields.iv_index,
                           ByteSpan(pdu.data() + 7, 7), mask);
    if (status != MeshStatus::Ok) {
        return status;
    }
    for (std::size_t i = 0; i < 6; ++i) {
        pdu[1 + i] = static_cast<Byte>(pdu[1 + i] ^ mask[i]);
    }
    return MeshStatus::Ok;
}

} // namespace gsb::mesh
