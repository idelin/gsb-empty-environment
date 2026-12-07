#pragma once

#include <cstddef>
#include <cstdint>

namespace sscp {

class Sha256;

void hmac_sha256(const std::uint8_t* key, std::size_t key_len,
                 const std::uint8_t* msg, std::size_t msg_len,
                 std::uint8_t out[32]);

// Two-part HMAC for callers that need incremental message feeding.
class HmacSha256 {
public:
    HmacSha256(const std::uint8_t* key, std::size_t key_len);
    ~HmacSha256();
    void update(const std::uint8_t* data, std::size_t n);
    void finish(std::uint8_t out[32]);

private:
    std::uint8_t k_[64];
    std::uint8_t ipad_[64];
    Sha256* inner_;
    bool finished_ = false;
};

} // namespace sscp
