#pragma once

#include "seos/core.hpp"

namespace seos {

constexpr std::size_t kMasterKeySize = 16;     // AES-128 主密钥
constexpr std::size_t kDiversifierSize = 8;    // 8 字节分散因子
constexpr std::size_t kAdfOidMaxSize = 64;     // ADF OID 最大长度

struct CardKeys {
    Bytes kEnc;  // 卡片专属认证加密密钥 K_ENC
    Bytes kMac;  // 卡片专属认证完整性密钥 K_MAC
};

// 依据主密钥 MK、ADF OID 与 8 字节分散因子 Diversifier 派生卡片专属
// 认证密钥 K_ENC / K_MAC。构造采用 CMAC 域分离 KDF：
//   K_ENC = AES-CMAC(MK, 0x45 || OID || Diversifier)
//   K_MAC = AES-CMAC(MK, 0x4D || OID || Diversifier)
// OID 与 Diversifier 同时进入两个派生输入，因此跨 ADF 或跨分散因子
// 必然得到不同密钥，从密钥层面阻断凭证密钥串用。
CardKeys deriveCardKeys(const Bytes& masterKey,
                        const Bytes& adfOid,
                        const Bytes& diversifier);

}  // namespace seos
