#pragma once

#include <array>
#include <functional>

#include "dlms/auth/common.hpp"

namespace dlms {
namespace auth {

using Tag12 = std::array<std::uint8_t, 12>;

struct GcmOpenRequest {
    SecuritySuite suite = SecuritySuite::Suite0;
    Bytes encryption_key;
    Bytes iv;
    Bytes aad;
    Bytes ciphertext;
    Tag12 authentication_tag{};
    bool encrypted = true;
};

using AesGcmOpenFunction =
    std::function<bool(const GcmOpenRequest&, Bytes& plaintext)>;

struct GmacRequest {
    SecuritySuite suite = SecuritySuite::Suite0;
    Bytes authentication_key;
    Bytes input;
};

using GmacFunction =
    std::function<bool(const GmacRequest&, Tag12& authentication_tag)>;

}  // namespace auth
}  // namespace dlms
