#include "gsb/mesh/ccm.hpp"

#include <cstring>

namespace gsb::mesh {

namespace {

constexpr std::size_t kCcmL = 2;

MeshStatus aes_block(const AesEcbCallback& aes,
                     const AesKey& key,
                     const Byte input[kAesBlockSize],
                     Byte output[kAesBlockSize]) {
    AesBlock in{};
    AesBlock out{};
    std::memcpy(in.data(), input, kAesBlockSize);
    MeshStatus status = aes_ecb_block(aes, key, in, out);
    if (status != MeshStatus::Ok) {
        return status;
    }
    std::memcpy(output, out.data(), kAesBlockSize);
    return MeshStatus::Ok;
}

Byte ccm_flags(bool has_aad, std::size_t tag_length, bool for_b0) noexcept {
    Byte flags = static_cast<Byte>(kCcmL - 1);
    if (for_b0) {
        if (has_aad) {
            flags |= 0x40u;
        }
        flags |= static_cast<Byte>(((tag_length - 2u) / 2u) << 3);
    }
    return flags;
}

void make_counter_block(const Nonce13& nonce, std::uint16_t counter, Byte block[kAesBlockSize]) {
    block[0] = static_cast<Byte>(kCcmL - 1);
    std::memcpy(block + 1, nonce.data(), kMeshNonceSize);
    write_be16(block + kAesBlockSize - kCcmL, counter);
}

Bytes build_cbc_input(ByteSpan aad, ByteSpan plaintext) {
    Bytes input;

    if (!aad.empty()) {
        if (aad.size() >= 0xFF00u) {
            // Mesh AAD values are tiny; retain explicit rejection rather than
            // implementing the long-form length encoding unused by Mesh PDUs.
            return {};
        }
        input.push_back(static_cast<Byte>((aad.size() >> 8) & 0xFFu));
        input.push_back(static_cast<Byte>(aad.size() & 0xFFu));
        input.insert(input.end(), aad.begin(), aad.end());
        while (input.size() % kAesBlockSize != 0) {
            input.push_back(0x00u);
        }
    }

    input.insert(input.end(), plaintext.begin(), plaintext.end());
    while (input.size() % kAesBlockSize != 0) {
        input.push_back(0x00u);
    }
    return input;
}

MeshStatus cbc_mac(const AesEcbCallback& aes,
                   const AesKey& key,
                   const Byte b0[kAesBlockSize],
                   ByteSpan aad,
                   ByteSpan plaintext,
                   AesBlock& mac) {
    std::memcpy(mac.data(), b0, kAesBlockSize);
    MeshStatus status = aes_block(aes, key, mac.data(), mac.data());
    if (status != MeshStatus::Ok) {
        return status;
    }

    Bytes cbc_input = build_cbc_input(aad, plaintext);
    if (aad.size() >= 0xFF00u) {
        return MeshStatus::InvalidArgument;
    }

    for (std::size_t offset = 0; offset < cbc_input.size(); offset += kAesBlockSize) {
        AesBlock block{};
        std::memcpy(block.data(), cbc_input.data() + offset, kAesBlockSize);
        for (std::size_t i = 0; i < kAesBlockSize; ++i) {
            mac[i] = static_cast<Byte>(mac[i] ^ block[i]);
        }
        status = aes_ecb_block(aes, key, mac, mac);
        if (status != MeshStatus::Ok) {
            return status;
        }
    }
    return MeshStatus::Ok;
}

MeshStatus ctr_crypt(const AesEcbCallback& aes,
                     const AesKey& key,
                     const Nonce13& nonce,
                     ByteSpan input,
                     Bytes& output) {
    output.assign(input.begin(), input.end());
    std::uint16_t counter = 1;
    std::size_t offset = 0;

    while (offset < input.size()) {
        Byte counter_block[kAesBlockSize]{};
        make_counter_block(nonce, counter, counter_block);
        AesBlock keystream{};
        MeshStatus status = aes_block(aes, key, counter_block, keystream.data());
        if (status != MeshStatus::Ok) {
            return status;
        }

        const std::size_t chunk = std::min<std::size_t>(kAesBlockSize, input.size() - offset);
        for (std::size_t i = 0; i < chunk; ++i) {
            output[offset + i] = static_cast<Byte>(input[offset + i] ^ keystream[i]);
        }
        ++counter;
        offset += chunk;
    }
    return MeshStatus::Ok;
}

} // namespace

Nonce13 make_network_nonce(bool ctl,
                           Byte ttl,
                           std::uint32_t sequence,
                           std::uint16_t source,
                           std::uint32_t iv_index) {
    Nonce13 nonce{};
    nonce[0] = 0x00u;
    nonce[1] = static_cast<Byte>((ctl ? 0x80u : 0x00u) | (ttl & 0x7Fu));
    write_be24(nonce.data() + 2, sequence & 0xFFFFFFu);
    write_be16(nonce.data() + 5, source);
    write_be32(nonce.data() + 7, iv_index);
    return nonce;
}

Nonce13 make_application_nonce(bool szmic,
                               std::uint32_t access_sequence_24,
                               std::uint16_t source,
                               std::uint16_t destination,
                               std::uint32_t iv_index) {
    Nonce13 nonce{};
    nonce[0] = 0x01u;
    nonce[1] = static_cast<Byte>(szmic ? 0x80u : 0x00u);
    write_be24(nonce.data() + 2, access_sequence_24 & 0xFFFFFFu);
    write_be16(nonce.data() + 5, source);
    write_be16(nonce.data() + 7, destination);
    write_be32(nonce.data() + 9, iv_index);
    return nonce;
}

MeshStatus ccm_seal(const AesEcbCallback& aes,
                    const AesKey& key,
                    const Nonce13& nonce,
                    ByteSpan plaintext,
                    ByteSpan additional_data,
                    std::size_t tag_length,
                    Bytes& ciphertext,
                    Bytes& tag) {
    if (!aes.valid()) {
        return MeshStatus::AesCallbackMissing;
    }
    if (tag_length != kNetMicShortSize && tag_length != kNetMicLongSize) {
        return MeshStatus::InvalidArgument;
    }
    if (plaintext.size() > 0xFFFFu || additional_data.size() >= 0xFF00u) {
        return MeshStatus::InvalidArgument;
    }

    Byte b0[kAesBlockSize]{};
    b0[0] = ccm_flags(!additional_data.empty(), tag_length, true);
    std::memcpy(b0 + 1, nonce.data(), kMeshNonceSize);
    write_be16(b0 + 14, static_cast<std::uint16_t>(plaintext.size()));

    AesBlock mac{};
    MeshStatus status = cbc_mac(aes, key, b0, additional_data, plaintext, mac);
    if (status != MeshStatus::Ok) {
        return status;
    }

    Byte a0[kAesBlockSize]{};
    make_counter_block(nonce, 0, a0);
    AesBlock tag_mask{};
    status = aes_block(aes, key, a0, tag_mask.data());
    if (status != MeshStatus::Ok) {
        return status;
    }

    tag.resize(tag_length);
    for (std::size_t i = 0; i < tag_length; ++i) {
        tag[i] = static_cast<Byte>(mac[i] ^ tag_mask[i]);
    }

    return ctr_crypt(aes, key, nonce, plaintext, ciphertext);
}

MeshStatus ccm_open(const AesEcbCallback& aes,
                    const AesKey& key,
                    const Nonce13& nonce,
                    ByteSpan ciphertext,
                    ByteSpan additional_data,
                    ByteSpan tag,
                    Bytes& plaintext) {
    if (!aes.valid()) {
        return MeshStatus::AesCallbackMissing;
    }
    if (tag.size() != kNetMicShortSize && tag.size() != kNetMicLongSize) {
        return MeshStatus::InvalidArgument;
    }
    if (ciphertext.size() > 0xFFFFu || additional_data.size() >= 0xFF00u) {
        return MeshStatus::InvalidArgument;
    }

    Bytes recovered;
    MeshStatus status = ctr_crypt(aes, key, nonce, ciphertext, recovered);
    if (status != MeshStatus::Ok) {
        return status;
    }

    Byte b0[kAesBlockSize]{};
    b0[0] = ccm_flags(!additional_data.empty(), tag.size(), true);
    std::memcpy(b0 + 1, nonce.data(), kMeshNonceSize);
    write_be16(b0 + 14, static_cast<std::uint16_t>(recovered.size()));

    AesBlock mac{};
    status = cbc_mac(aes, key, b0, additional_data, ByteSpan(recovered), mac);
    if (status != MeshStatus::Ok) {
        return status;
    }

    Byte a0[kAesBlockSize]{};
    make_counter_block(nonce, 0, a0);
    AesBlock tag_mask{};
    status = aes_block(aes, key, a0, tag_mask.data());
    if (status != MeshStatus::Ok) {
        return status;
    }

    Bytes expected_tag(tag.size());
    for (std::size_t i = 0; i < tag.size(); ++i) {
        expected_tag[i] = static_cast<Byte>(mac[i] ^ tag_mask[i]);
    }

    if (!constant_time_equal(ByteSpan(expected_tag), tag)) {
        return MeshStatus::MicMismatch;
    }

    plaintext = std::move(recovered);
    return MeshStatus::Ok;
}

} // namespace gsb::mesh
