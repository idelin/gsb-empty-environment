#pragma once

#include "vtl/error.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <vector>

namespace vtl {

using Sha256Digest = std::array<uint8_t, 32>;

// 纯标准库 SHA-256（用于仿真 HVCI 签名校验流水线）。
Sha256Digest sha256(const uint8_t* data, std::size_t length);
Sha256Digest sha256(const std::vector<uint8_t>& bytes);
std::string toHex(const Sha256Digest& digest);

// 代码签名策略：签名携带代码摘要，且摘要必须位于受信任 CI 策略中。
class SignatureAuthority {
public:
    void trustDigest(const Sha256Digest& digest);
    bool isTrusted(const Sha256Digest& digest) const;

    // 先校验 code 的 SHA-256 是否等于 signedDigest（防篡改），
    // 再校验该摘要是否被可信签名策略放行（防未授权签名）。
    Status verify(const std::vector<uint8_t>& code,
                  const Sha256Digest& signedDigest) const;

private:
    std::set<Sha256Digest> trustedDigests_;
};

} // namespace vtl
