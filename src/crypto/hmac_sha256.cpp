#include "crypto/hmac_sha256.h"

#include <cstring>

#include "crypto/sha256.h"
#include "sscp_internal.h"

namespace sscp {

namespace {
void derive_pads(const std::uint8_t* key, std::size_t key_len,
                 std::uint8_t ipad[64], std::uint8_t opad[64]) {
    std::uint8_t norm[64];
    std::memset(norm, 0, sizeof(norm));
    if (key_len > 64) {
        Sha256::hash(key, key_len, norm); // remaining bytes stay zero
    } else {
        std::memcpy(norm, key, key_len);
    }
    for (int i = 0; i < 64; ++i) {
        ipad[i] = norm[i] ^ 0x36;
        opad[i] = norm[i] ^ 0x5c;
    }
    secure_zero(norm, sizeof(norm));
}
} // namespace

void hmac_sha256(const std::uint8_t* key, std::size_t key_len,
                 const std::uint8_t* msg, std::size_t msg_len,
                 std::uint8_t out[32]) {
    std::uint8_t ipad[64], opad[64];
    derive_pads(key, key_len, ipad, opad);

    std::uint8_t inner[32];
    {
        Sha256 ctx;
        ctx.update(ipad, 64);
        ctx.update(msg, msg_len);
        ctx.finish(inner);
    }
    {
        Sha256 ctx;
        ctx.update(opad, 64);
        ctx.update(inner, 32);
        ctx.finish(out);
    }
    secure_zero(ipad, sizeof(ipad));
    secure_zero(opad, sizeof(opad));
    secure_zero(inner, sizeof(inner));
}

HmacSha256::HmacSha256(const std::uint8_t* key, std::size_t key_len) {
    std::uint8_t opad[64];
    derive_pads(key, key_len, ipad_, opad);
    std::memcpy(k_, opad, 64); // reuse k_ as stored outer pad
    secure_zero(opad, sizeof(opad));
    inner_ = new Sha256();
    inner_->update(ipad_, 64);
}

HmacSha256::~HmacSha256() {
    if (inner_ != nullptr) {
        delete inner_;
        inner_ = nullptr;
    }
    secure_zero(k_, sizeof(k_));
    secure_zero(ipad_, sizeof(ipad_));
}

void HmacSha256::update(const std::uint8_t* data, std::size_t n) {
    if (inner_ == nullptr) {
        return;
    }
    inner_->update(data, n);
}

void HmacSha256::finish(std::uint8_t out[32]) {
    if (finished_ || inner_ == nullptr) {
        std::memset(out, 0, 32);
        return;
    }
    finished_ = true;
    std::uint8_t inner[32];
    inner_->finish(inner);
    delete inner_;
    inner_ = nullptr;
    Sha256 ctx;
    ctx.update(k_, 64);
    ctx.update(inner, 32);
    ctx.finish(out);
    secure_zero(k_, sizeof(k_));
    secure_zero(ipad_, sizeof(ipad_));
    secure_zero(inner, sizeof(inner));
}

} // namespace sscp
