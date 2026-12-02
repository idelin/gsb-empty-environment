#pragma once

#include "dlms/common.hpp"

#include <functional>

namespace dlms {

// Parameters handed to the caller-injected AES-GCM callback.
//
// The library itself contains no cipher implementation: all AES-GCM / GMAC
// work is delegated to the host (which may wrap OpenSSL, a hardware module or
// a test double). This keeps the library zero third-party dependencies.
struct GcmRequest {
    ByteView key;         // AES key (16/24/32 bytes for Suite 0/1/2)
    ByteView iv;          // 12-byte IV = Sender System Title || IC
    ByteView aad;         // Additional authenticated data (SC || AK, ...)
    ByteView ciphertext;  // Frame payload ciphertext; empty for pure GMAC
    ByteView tag;         // 12-byte GCM/GMAC tag to verify
};

// Callback that must verify `tag` for the given GCM parameters and, when
// ciphertext is non-empty, decrypt it into `plaintext`.
//
// Return value:
//   true  -> tag verified (and plaintext filled for encrypted inputs)
//   false -> authentication failure, malformed parameters or crypto error
//
// For the HLS Pass 3/Pass 4 challenge tags the library invokes the same
// callback with an empty ciphertext (GMAC semantics); the challenge is bound
// through the AAD supplied by the session.
using GcmOpenCallback = std::function<bool(const GcmRequest& request, Bytes& plaintext)>;

}  // namespace dlms
