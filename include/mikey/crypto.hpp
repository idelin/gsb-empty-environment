#pragma once

#include "mikey/mikey.hpp"

namespace mikey::crypto {

Bytes sha256(ByteView data);
Bytes hmac_sha256(ByteView key, ByteView data);
Bytes aes_128_ctr(ByteView key, ByteView iv, ByteView input);

}  // namespace mikey::crypto
