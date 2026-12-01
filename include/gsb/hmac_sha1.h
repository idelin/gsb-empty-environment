#ifndef GSB_HMAC_SHA1_H
#define GSB_HMAC_SHA1_H

#include <cstddef>
#include <cstdint>

#include "gsb/common.h"
#include "gsb/sha1.h"

namespace gsb {

void hmac_sha1(const std::uint8_t* key,
                std::size_t key_length,
                const std::uint8_t* message,
                std::size_t message_length,
                std::uint8_t mac[kSha1DigestSize]) noexcept;

void hmac_sha1_80(const std::uint8_t* key,
                  std::size_t key_length,
                  const std::uint8_t* message,
                  std::size_t message_length,
                  std::uint8_t tag[kHmacSha180TagSize]) noexcept;

}  // namespace gsb

#endif
