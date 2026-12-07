#include "ospf_crypto/hmac_sha256.h"

#include <algorithm>
#include <cstring>

namespace ospf {

HmacSha256::HmacSha256(const std::uint8_t* key, std::size_t key_size)
{
    std::array<std::uint8_t, kBlockSize> key_block{};

    if (key_size > kBlockSize) {
        const auto hashed = Sha256::digest(key, key_size);
        std::copy(hashed.begin(), hashed.end(), key_block.begin());
    } else if (key_size != 0 && key != nullptr) {
        std::memcpy(key_block.data(), key, key_size);
    }

    std::array<std::uint8_t, kBlockSize> inner_key{};
    for (std::size_t i = 0; i < kBlockSize; ++i) {
        inner_key[i] = static_cast<std::uint8_t>(key_block[i] ^ 0x36u);
        outer_key_[i] = static_cast<std::uint8_t>(key_block[i] ^ 0x5cu);
    }

    inner_.update(inner_key.data(), inner_key.size());
}

HmacSha256::HmacSha256(const std::vector<std::uint8_t>& key)
    : HmacSha256(key.data(), key.size())
{
}

HmacSha256::HmacSha256(const std::array<std::uint8_t, kDigestSize>& key)
    : HmacSha256(key.data(), key.size())
{
}

void HmacSha256::update(const std::uint8_t* data, std::size_t size)
{
    if (!finalized_) {
        inner_.update(data, size);
    }
}

void HmacSha256::update(const std::vector<std::uint8_t>& data)
{
    update(data.data(), data.size());
}

std::array<std::uint8_t, HmacSha256::kDigestSize> HmacSha256::finalize()
{
    if (!finalized_) {
        finalized_ = true;
    }

    const auto inner_digest = inner_.finalize();
    Sha256 outer;
    outer.update(outer_key_.data(), outer_key_.size());
    outer.update(inner_digest.data(), inner_digest.size());
    return outer.finalize();
}

std::array<std::uint8_t, HmacSha256::kDigestSize>
hmac_sha256(const std::uint8_t* key, std::size_t key_size,
            const std::uint8_t* data, std::size_t data_size)
{
    HmacSha256 hmac(key, key_size);
    hmac.update(data, data_size);
    return hmac.finalize();
}

std::array<std::uint8_t, HmacSha256::kDigestSize>
hmac_sha256(const std::vector<std::uint8_t>& key,
            const std::vector<std::uint8_t>& data)
{
    return hmac_sha256(key.data(), key.size(), data.data(), data.size());
}

} // namespace ospf
