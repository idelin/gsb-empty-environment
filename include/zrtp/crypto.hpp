#ifndef ZRTP_CRYPTO_HPP
#define ZRTP_CRYPTO_HPP

#include <functional>

#include "bytes.hpp"

namespace zrtp {

using Sha256Callback = std::function<Digest(ByteView)>;
using HmacSha256Callback = std::function<Digest(ByteView, ByteView)>;

struct CryptoCallbacks {
    Sha256Callback sha256;
    HmacSha256Callback hmac_sha256;
};

Digest sha256(ByteView data);
Digest hmac_sha256(ByteView key, ByteView data);

// A complete, dependency-free SHA-256/HMAC-SHA-256 implementation.  Hosts
// with hardware-accelerated or FIPS-validated primitives should inject their
// own callbacks through CryptoCallbacks instead.
CryptoCallbacks default_crypto();

Mac mac8(const Digest& digest) noexcept;

}  // namespace zrtp

#endif  // ZRTP_CRYPTO_HPP
