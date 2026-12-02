#ifndef ZRTP_AUTH_HPP
#define ZRTP_AUTH_HPP

#include "bytes.hpp"
#include "crypto.hpp"
#include "error.hpp"

namespace zrtp {

Result<Digest> hash_sha256(const CryptoCallbacks& crypto, ByteView data);
Result<Mac> compute_mac8(const CryptoCallbacks& crypto, ByteView key,
                        ByteView covered);
Status verify_mac8(const CryptoCallbacks& crypto, ByteView key,
                  ByteView covered, const Mac& expected);
Status verify_hash_image(const CryptoCallbacks& crypto, const Digest& preimage,
                         const Digest& commitment);

}  // namespace zrtp

#endif  // ZRTP_AUTH_HPP
