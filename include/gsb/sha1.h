#ifndef GSB_SHA1_H
#define GSB_SHA1_H

#include <cstddef>
#include <cstdint>

#include "gsb/common.h"

namespace gsb {

class Sha1 {
public:
    Sha1() noexcept;

    void reset() noexcept;
    void update(const std::uint8_t* data, std::size_t length) noexcept;
    void finalize(std::uint8_t digest[kSha1DigestSize]) noexcept;

private:
    void transform(const std::uint8_t block[64]) noexcept;

    std::uint32_t state_[5];
    std::uint64_t bit_length_;
    std::uint8_t buffer_[64];
    std::size_t buffer_length_;
    bool finalized_;
};

void sha1(const std::uint8_t* data,
           std::size_t length,
           std::uint8_t digest[kSha1DigestSize]) noexcept;

}  // namespace gsb

#endif
