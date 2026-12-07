#pragma once

#include <memory>

#include "seos/channel.hpp"
#include "seos/handshake.hpp"

namespace seos {

// 凭证属性读写使用的 ISO 7816-4 风格指令码（本库线上约定）。
constexpr std::uint8_t kClaSecure = 0x80;
constexpr std::uint8_t kInsReadAttribute = 0xB0;   // READ BINARY
constexpr std::uint8_t kInsWriteAttribute = 0xD6;   // UPDATE BINARY
constexpr std::uint8_t kSwSuccess1 = 0x90;
constexpr std::uint8_t kSwSuccess2 = 0x00;

enum class HostState {
    Idle,                // 尚未发起认证
    PendingChallenge,    // 已生成读卡器挑战，等待卡片载荷
    Authenticated        // 双向认证完成，安全通道可用
};

struct ReaderChallenge {
    Bytes rndIfd;  // 读卡器随机数 Rnd.IFD（16 字节）
    Bytes kIfd;    // 读卡器密钥贡献 K.IFD（16 字节）
};

struct ProtectedRequest {
    ApduHeader header;
    Bytes data;
};

// 读卡器固件宿主侧门面：持有 MK + ADF OID + Diversifier，驱动双向认证
// 与安全报文通道，并在状态机层面阻断所有越权/重放/串用行为。
class SeosHost {
public:
    SeosHost(Bytes masterKey, Bytes adfOid, Bytes diversifier);

    HostState state() const { return state_; }
    const Bytes& adfOid() const { return oid_; }
    const SessionKeys& sessionKeys() const { return session_; }

    // 第一步：生成 Rnd.IFD / K.IFD 并进入 PendingChallenge。
    Result<ReaderChallenge> beginAuthentication();

    // 第二步：解析卡片返回的大端二进制认证载荷，完成 OID/反射/双向
    // 循环移位响应校验并派生会话密钥；成功后进入 Authenticated。
    Result<SessionKeys> authenticate(const Bytes& payloadWire);

    // 受保护凭证属性读/写：返回可交给读卡器传输层的完整安全帧
    // （4 字节指令头 + 安全报文）。未认证时返回 NotAuthenticated。
    Result<Bytes> readAttributeFrame(std::uint8_t attributeId);
    Result<Bytes> writeAttributeFrame(std::uint8_t attributeId, const Bytes& data);

    // 处理卡片响应帧。细粒度版本返回 MacInvalid/PaddingInvalid/SSC 等状态；
    // 统一版本把所有密码学/帧解析失败映射为不可区分的 SecureRejected，
    // 用于防填充预言机的宿主入站边界。
    Result<Bytes> openResponseFrameDetailed(const Bytes& frame);
    Result<Bytes> receiveResponseFrame(const Bytes& frame);

private:
    Result<Bytes> protectCommand(std::uint8_t ins, std::uint8_t p1, const Bytes& data);

    Bytes masterKey_;
    Bytes oid_;
    Bytes diversifier_;
    CardKeys authKeys_;

    HostState state_ = HostState::Idle;
    bool hasPendingChallenge_ = false;
    Bytes pendingRndIfd_;
    Bytes pendingKIfd_;

    SessionKeys session_;
    std::unique_ptr<SecureChannel> channel_;
};

// 卡片/凭证侧模拟器与对端实现：用同一组 MK+OID+Diversifier 派生相同
// 卡片密钥，构造认证载荷并在安全通道内打开命令、封装响应。
class SeosCard {
public:
    SeosCard(Bytes masterKey, Bytes adfOid, Bytes diversifier);

    // 使用内部随机源生成 Rnd.ICC / K.ICC（保证不等于 Rnd.IFD）。
    Bytes createAuthPayload(const Bytes& rndIfd, const Bytes& kIfd);

    // 确定性重载：显式指定 Rnd.ICC / K.ICC，供测试构造反射/正常向量。
    Bytes createAuthPayload(const Bytes& rndIfd, const Bytes& kIfd,
                            const Bytes& rndIcc, const Bytes& kIcc);

    bool authenticated() const { return authenticated_; }

    // 打开宿主发来的完整安全命令帧，返回指令头与解密后的属性数据。
    Result<ProtectedRequest> openCommandFrame(const Bytes& frame);

    // 依据命令头构造成功响应头 {CLA,INS,90,00} 并封装响应数据帧。
    Bytes sealResponseFrame(const ProtectedRequest& request, const Bytes& responseData);

private:
    Bytes masterKey_;
    Bytes oid_;
    Bytes diversifier_;
    CardKeys authKeys_;

    bool authenticated_ = false;
    SessionKeys session_;
    std::unique_ptr<SecureChannel> channel_;
};

}  // namespace seos
