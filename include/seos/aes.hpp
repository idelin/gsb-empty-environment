#pragma once

#include "seos/core.hpp"

namespace seos {

constexpr std::size_t kAes128BlockSize = 16;
constexpr std::size_t kAes128KeySize = 16;
constexpr std::size_t kCmacTagSize = 16;

// 纯 C++17 实现的 FIPS-197 AES-128 分组密码。
class Aes128 {
public:
    explicit Aes128(const Bytes& key);
    explicit Aes128(const std::uint8_t key[kAes128KeySize]);

    Aes128(const Aes128&) = default;
    Aes128& operator=(const Aes128&) = default;

    void encryptBlock(const std::uint8_t in[kAes128BlockSize],
                      std::uint8_t out[kAes128BlockSize]) const;
    void decryptBlock(const std::uint8_t in[kAes128BlockSize],
                      std::uint8_t out[kAes128BlockSize]) const;

private:
    void expandKey(const std::uint8_t key[kAes128KeySize]);

    std::uint8_t roundKeys_[176]{};  // 11 组轮密钥 × 16 字节
};

// 输入必须是 16 字节整数倍；IV 长度为 16。
Bytes aesCbcEncryptBlocks(const Aes128& aes,
                         const std::uint8_t iv[kAes128BlockSize],
                         const Bytes& alignedPlaintext);
Bytes aesCbcDecryptBlocks(const Aes128& aes,
                          const std::uint8_t iv[kAes128BlockSize],
                          const Bytes& alignedCiphertext);

// NIST SP 800-38B AES-128-CMAC，输出完整 16 字节标签。
Bytes aesCmac(const Aes128& aes, const Bytes& message);
Bytes aesCmac(const Bytes& key, const Bytes& message);

// ISO/IEC 7816-4 安全报文填充：追加 0x80 后补 0x00 至分组边界；
// 明文恰好分组对齐时仍追加一个完整填充块（填充长度恒为 1..16）。
Bytes iso7816Pad(const Bytes& plaintext);

// 校验并去除 ISO/IEC 7816-4 填充。校验失败返回 false，不抛出异常。
bool iso7816Unpad(const Bytes& padded, Bytes& plaintext);

}  // namespace seos
