#pragma once

#include "ft_wlc/bytes.hpp"
#include "ft_wlc/ie.hpp"
#include "ft_wlc/status.hpp"

#include <functional>

namespace ft_wlc {

// Caller-supplied HMAC-SHA256 primitive. Production hosts may adapt OpenSSL,
// a platform crypto API, or a hardware-backed provider. The library never
// links a third-party crypto library.
using HmacSha256Callback =
    std::function<Bytes(const Bytes& key, const Bytes& message)>;

HmacSha256Callback builtinHmacSha256Callback();

Bytes sha256(ByteView input);
Bytes hmacSha256(ByteView key, ByteView message);

// IEEE 802.11-style KDF-Hash-Length used by this library's FT profile.
// Each block is:
//   le16(counter) || label || 0x00 || context || le16(requested_output_bits)
// and each block is authenticated with the injected HMAC-SHA256 callback.
Status kdfHashLength(const HmacSha256Callback& hmac,
                     ByteView key,
                     ByteView label,
                     ByteView context,
                     std::size_t outputBytes,
                     Bytes& output);

// RFC 4493 AES-128-CMAC, used for the 16-byte FT MIC with CCMP/FT AKMs.
Bytes aes128Cmac(ByteView key, ByteView message);

// HMAC-SHA256 MIC truncated to the FTIE's fixed 16-byte MIC field.
Bytes hmacSha256TruncatedMic(ByteView key, ByteView message,
                             std::size_t micLength = kMicLength);

}  // namespace ft_wlc
