#pragma once

#include "ldacs/common.hpp"

namespace ldacs {

// HKDF-SHA-256 (RFC 5869). The MAKE session root key is the input keying
// material; the protocol salt and the directional/channel info labels provide
// domain separation for control-plane MAC keys and user-plane AEAD keys.
Key32 hkdfSha256Extract(const Bytes& salt, const Bytes& inputKeyMaterial);
Bytes hkdfSha256Expand(const Key32& prk, const Bytes& info, size_t outputLength);

// Convenience wrapper with the fixed LDACS MAKE salt.
Bytes hkdfSha256(const Key32& makeRoot, const Bytes& info, size_t outputLength);

} // namespace ldacs
