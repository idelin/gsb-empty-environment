#pragma once

#include "gsb/mesh/aes_cmac.hpp"

namespace gsb::mesh {

using Nonce13 = std::array<Byte, kMeshNonceSize>;

// RFC 3610 AES-CCM with L=2 (13-byte nonce), as used by Bluetooth Mesh.
// Supported Mesh MIC lengths are 4 and 8 octets.
MeshStatus ccm_seal(const AesEcbCallback& aes,
                    const AesKey& key,
                    const Nonce13& nonce,
                    ByteSpan plaintext,
                    ByteSpan additional_data,
                    std::size_t tag_length,
                    Bytes& ciphertext,
                    Bytes& tag);

// Decrypts and verifies a CCM ciphertext/tag pair. Plaintext is returned only
// after the tag comparison succeeds. Tag comparison is constant-time.
MeshStatus ccm_open(const AesEcbCallback& aes,
                    const AesKey& key,
                    const Nonce13& nonce,
                    ByteSpan ciphertext,
                    ByteSpan additional_data,
                    ByteSpan tag,
                    Bytes& plaintext);

// Mesh-specific helpers keep nonce construction next to the CCM implementation.
Nonce13 make_network_nonce(bool ctl,
                           Byte ttl,
                           std::uint32_t sequence,
                           std::uint16_t source,
                           std::uint32_t iv_index);

Nonce13 make_application_nonce(bool szmic,
                               std::uint32_t access_sequence_24,
                               std::uint16_t source,
                               std::uint16_t destination,
                               std::uint32_t iv_index);

} // namespace gsb::mesh
