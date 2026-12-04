#pragma once

#include "gsb/mesh/mesh_types.hpp"

namespace gsb::mesh {

using AesBlock = std::array<Byte, kAesBlockSize>;
using AesKey = std::array<Byte, kAesKeySize>;

// One raw AES-128-ECB block. Returns MeshStatus::AesCallbackMissing when no
// host callback is installed.
MeshStatus aes_ecb_block(const AesEcbCallback& aes,
                         const AesKey& key,
                         const AesBlock& input,
                         AesBlock& output);

// RFC 4493 AES-CMAC with a 128-bit output.
MeshStatus aes_cmac(const AesEcbCallback& aes,
                    const AesKey& key,
                    ByteSpan message,
                    AesBlock& mac);

// Convenience overload for fixed labels and byte buffers.
MeshStatus aes_cmac(const AesEcbCallback& aes,
                     const AesKey& key,
                     const Bytes& message,
                     AesBlock& mac);

} // namespace gsb::mesh
