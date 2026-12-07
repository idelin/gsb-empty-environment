#ifndef OSPF_CRYPTO_HMAC_SHA256_H
#define OSPF_CRYPTO_HMAC_SHA256_H

#include "ospf_crypto/sha256.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace ospf {

class HmacSha256 {
public:
    static constexpr std::size_t kBlockSize = Sha256::kBlockSize;
    static constexpr std::size_t kDigestSize = Sha256::kDigestSize;

    HmacSha256(const std::uint8_t* key, std::size_t key_size);
    explicit HmacSha256(const std::vector<std::uint8_t>& key);
    explicit HmacSha256(const std::array<std::uint8_t, kDigestSize>& key);

    void update(const std::uint8_t* data, std::size_t size);
    void update(const std::vector<std::uint8_t>& data);
    std::array<std::uint8_t, kDigestSize> finalize();

private:
    Sha256 inner_;
    std::array<std::uint8_t, kBlockSize> outer_key_{};
    bool finalized_{false};
};

std::array<std::uint8_t, HmacSha256::kDigestSize>
hmac_sha256(const std::uint8_t* key, std::size_t key_size,
            const std::uint8_t* data, std::size_t data_size);

std::array<std::uint8_t, HmacSha256::kDigestSize>
hmac_sha256(const std::vector<std::uint8_t>& key,
            const std::vector<std::uint8_t>& data);

} // namespace ospf

#endif
