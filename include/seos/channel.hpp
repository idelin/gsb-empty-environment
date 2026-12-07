#pragma once

#include "seos/aes.hpp"
#include "seos/core.hpp"

namespace seos {

// ISO/IEC 7816-4 风格四字节指令头 CLA/INS/P1/P2；响应方向复用
// {CLA, INS, SW1=0x90, SW2=0x00} 作为被认证的响应头。
struct ApduHeader {
    std::uint8_t cla = 0x80;
    std::uint8_t ins = 0x00;
    std::uint8_t p1 = 0x00;
    std::uint8_t p2 = 0x00;

    Bytes encode() const;
    static ApduHeader fromBytes(const std::uint8_t* p);
};

// 安全报文对象：SSC + 数据对象（IV || CBC 密文）+ 16 字节 CMAC。
// CMAC 覆盖输入为 SSC(8,BE) || 指令头(4) || dataObject。
struct SecureMessage {
    std::uint64_t ssc = 0;
    Bytes dataObject;  // 前 16 字节为随机 IV，其余为 CBC 密文
    Bytes mac;         // AES-128-CMAC 完整标签
};

// 紧凑大端帧：magic "SMS1"(4) | SSC u64 | dataLen u16 | macLen u16 |
//              dataObject | mac
Bytes encodeSecureMessage(const SecureMessage& message);
Result<SecureMessage> decodeSecureMessage(const Bytes& wire);

// 单端安全通道：发送侧 SSC 从 initialSsc 起每次 seal 严格 +1；
// 接收侧只接受 SSC 严格大于已接受最大值的报文，同一 SSC 视为重放、
// 更小值视为回退。open 返回细粒度状态，便于集成方与测试定位；
// 宿主入站边界（SeosHost::receiveResponseFrame）会把密码学失败
// 统一映射为 SecureRejected。
class SecureChannel {
public:
    SecureChannel(Bytes ksEnc, Bytes ksMac, std::uint64_t initialSsc);

    // 填充 -> CBC 加密（随机 IV 随数据对象携带）-> CMAC；SSC 自增。
    Result<SecureMessage> seal(const ApduHeader& header, const Bytes& plaintext);

    // SSC 防重放 -> CMAC 常量时间核验 -> CBC 解密 -> 7816-4 去填充。
    Result<Bytes> open(const ApduHeader& header, const SecureMessage& message);
    Result<Bytes> openWire(const ApduHeader& header, const Bytes& wire);

    std::uint64_t nextTxSsc() const { return txSsc_; }
    bool hasAcceptedRx() const { return hasRx_; }
    std::uint64_t lastAcceptedRxSsc() const { return lastRxSsc_; }

private:
    Bytes ksEnc_;
    Bytes ksMac_;
    Aes128 encAes_;
    Aes128 macAes_;
    std::uint64_t txSsc_;
    bool hasRx_ = false;
    std::uint64_t lastRxSsc_ = 0;
};

}  // namespace seos
