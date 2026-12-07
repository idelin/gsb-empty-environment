#pragma once

#include "seos/core.hpp"
#include "seos/keys.hpp"

namespace seos {

constexpr std::size_t kNonceSize = 16;   // Rnd.ICC / Rnd.IFD / K.ICC / K.IFD
constexpr unsigned kRotationIccBits = 23;
constexpr unsigned kRotationIfdBits = 47;

// 大端序二进制双向认证挑战-响应载荷。
// 线上布局（全部多字节整数大端）：
//   offset 0  u8[4]  magic = "SEOS" (0x53 45 4F 53)
//   offset 4  u8     version = 1
//   offset 5  u16be  oidLength
//   offset 7  u8[]   adfOid
//   随后固定 6 × 16 字节，顺序为：
//     Rnd.ICC, Rnd.IFD, K.ICC, K.IFD, Resp.ICC(循环移位后), Resp.IFD(循环移位后)
struct AuthPayload {
    Bytes oid;
    Bytes rndIcc;
    Bytes rndIfd;
    Bytes kIcc;
    Bytes kIfd;
    Bytes respIcc;  // rotl128(CMAC(K_MAC, 0x11 || transcript), 23)
    Bytes respIfd;  // rotl128(CMAC(K_MAC, 0x22 || transcript), 47)
};

struct SessionKeys {
    Bytes ksEnc;          // 会话加密密钥 KS_ENC（16 字节）
    Bytes ksMac;          // 会话认证密钥 KS_MAC（16 字节）
    std::uint64_t sscInitial = 0;  // 派生的 64 位初始 SSC
};

// 128 位块循环左移 bits 位（按大端位序编号，bits 自动模 128）。
Bytes rotateLeft128(const Bytes& block, unsigned bits);

// 序列化/解析大端序认证载荷；解析器对截断、魔数、版本与长度严格校验。
Bytes encodeAuthPayload(const AuthPayload& payload);
Result<AuthPayload> decodeAuthPayload(const Bytes& wire);

// 构造完整双向认证载荷（由卡片/对端模拟器使用），自动计算并填入
// 两个循环移位响应。四个随机/贡献字段必须各为 16 字节。
AuthPayload buildAuthPayload(const CardKeys& keys,
                             const Bytes& adfOid,
                             const Bytes& rndIfd,
                             const Bytes& kIfd,
                             const Bytes& rndIcc,
                             const Bytes& kIcc);

// 仅派生会话密钥与初始 SSC（要求载荷字段已就绪）。
SessionKeys deriveSessionKeys(const CardKeys& authKeys, const AuthPayload& payload);

// 核心校验：OID 绑定 → Rnd.IFD 反射阻断 → 常量时间校验两个循环移位响应
// → 派生 KS_ENC/KS_MAC/SSC。任一环节失败返回对应拒绝状态。
Result<SessionKeys> verifyAuthPayload(const CardKeys& authKeys,
                                     const Bytes& expectedOid,
                                     const AuthPayload& payload);

// 便捷入口：先按 MK+OID+Diversifier 派生卡片密钥，再解析线上载荷并校验。
Result<SessionKeys> verifyAuthWire(const Bytes& masterKey,
                                  const Bytes& adfOid,
                                  const Bytes& diversifier,
                                  const Bytes& payloadWire);

}  // namespace seos
