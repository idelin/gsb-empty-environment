#include "seos/endpoint.hpp"

#include <stdexcept>

namespace seos {

namespace {

// 完整安全帧 = 4 字节 APDU 头 || encodeSecureMessage(message)。
Bytes frameWithHeader(const ApduHeader& header, const Bytes& secureWire) {
    Bytes frame = header.encode();
    frame.insert(frame.end(), secureWire.begin(), secureWire.end());
    return frame;
}

// 从完整帧中拆出 4 字节头与安全报文体。
Result<ApduHeader> splitFrameHeader(const Bytes& frame, Bytes& secureWire) {
    if (frame.size() < 4) {
        return Result<ApduHeader>::reject(Status::MalformedPayload);
    }
    ApduHeader header = ApduHeader::fromBytes(frame.data());
    secureWire = Bytes(frame.begin() + 4, frame.end());
    return Result<ApduHeader>::ok(header);
}

}  // namespace

SeosHost::SeosHost(Bytes masterKey, Bytes adfOid, Bytes diversifier)
    : masterKey_(std::move(masterKey)),
      oid_(std::move(adfOid)),
      diversifier_(std::move(diversifier)),
      authKeys_(deriveCardKeys(masterKey_, oid_, diversifier_)) {}

Result<ReaderChallenge> SeosHost::beginAuthentication() {
    ReaderChallenge challenge;
    challenge.rndIfd = randomBytes(kNonceSize);
    challenge.kIfd = randomBytes(kNonceSize);

    // 极小概率下随机数与自身贡献重复无安全影响；这里仅保证两个字段不同。
    while (constantTimeEqual(challenge.rndIfd, challenge.kIfd)) {
        challenge.kIfd = randomBytes(kNonceSize);
    }

    pendingRndIfd_ = challenge.rndIfd;
    pendingKIfd_ = challenge.kIfd;
    hasPendingChallenge_ = true;
    state_ = HostState::PendingChallenge;
    return Result<ReaderChallenge>::ok(std::move(challenge));
}

Result<SessionKeys> SeosHost::authenticate(const Bytes& payloadWire) {
    Result<AuthPayload> decoded = decodeAuthPayload(payloadWire);
    if (!decoded.ok()) {
        return Result<SessionKeys>::reject(decoded.status());
    }
    const AuthPayload& payload = decoded.value();

    // 载荷必须绑定本次读卡器挑战，防止把其他会话的载荷注入本状态机。
    if (hasPendingChallenge_) {
        if (!constantTimeEqual(payload.rndIfd, pendingRndIfd_) ||
            !constantTimeEqual(payload.kIfd, pendingKIfd_)) {
            return Result<SessionKeys>::reject(Status::AuthenticationFailed);
        }
    }

    Result<SessionKeys> verified = verifyAuthPayload(authKeys_, oid_, payload);
    if (!verified.ok()) {
        // 认证失败保持 Pending/Idle 状态，调用方可重新发起；绝不进入 Authenticated。
        return verified;
    }

    session_ = verified.value();
    channel_ = std::make_unique<SecureChannel>(session_.ksEnc, session_.ksMac,
                                              session_.sscInitial);
    hasPendingChallenge_ = false;
    state_ = HostState::Authenticated;
    return Result<SessionKeys>::ok(session_);
}

Result<Bytes> SeosHost::protectCommand(std::uint8_t ins, std::uint8_t p1,
                                       const Bytes& data) {
    if (state_ != HostState::Authenticated || channel_ == nullptr) {
        return Result<Bytes>::reject(Status::NotAuthenticated);
    }
    ApduHeader header{kClaSecure, ins, p1, 0x00};
    Result<SecureMessage> sealed = channel_->seal(header, data);
    if (!sealed.ok()) {
        return Result<Bytes>::reject(sealed.status());
    }
    return Result<Bytes>::ok(frameWithHeader(header, encodeSecureMessage(sealed.value())));
}

Result<Bytes> SeosHost::readAttributeFrame(std::uint8_t attributeId) {
    return protectCommand(kInsReadAttribute, attributeId, Bytes{});
}

Result<Bytes> SeosHost::writeAttributeFrame(std::uint8_t attributeId, const Bytes& data) {
    return protectCommand(kInsWriteAttribute, attributeId, data);
}

Result<Bytes> SeosHost::openResponseFrameDetailed(const Bytes& frame) {
    if (state_ != HostState::Authenticated || channel_ == nullptr) {
        return Result<Bytes>::reject(Status::NotAuthenticated);
    }
    Bytes secureWire;
    Result<ApduHeader> headerResult = splitFrameHeader(frame, secureWire);
    if (!headerResult.ok()) {
        return Result<Bytes>::reject(headerResult.status());
    }
    Result<SecureMessage> decoded = decodeSecureMessage(secureWire);
    if (!decoded.ok()) {
        return Result<Bytes>::reject(decoded.status());
    }
    return channel_->open(headerResult.value(), decoded.value());
}

Result<Bytes> SeosHost::receiveResponseFrame(const Bytes& frame) {
    Result<Bytes> detailed = openResponseFrameDetailed(frame);
    if (detailed.ok()) {
        return detailed;
    }
    switch (detailed.status()) {
        // 填充预言机相关的全部密码学/帧失败收敛为同一个不可区分拒绝状态。
        case Status::MalformedPayload:
        case Status::MacInvalid:
        case Status::PaddingInvalid:
        case Status::SecureRejected:
            return Result<Bytes>::reject(Status::SecureRejected);
        default:
            // SSC 回退/重放与未认证属于状态机事件，保留可观测状态。
            return detailed;
    }
}

SeosCard::SeosCard(Bytes masterKey, Bytes adfOid, Bytes diversifier)
    : masterKey_(std::move(masterKey)),
      oid_(std::move(adfOid)),
      diversifier_(std::move(diversifier)),
      authKeys_(deriveCardKeys(masterKey_, oid_, diversifier_)) {}

Bytes SeosCard::createAuthPayload(const Bytes& rndIfd, const Bytes& kIfd) {
    Bytes rndIcc = randomBytes(kNonceSize);
    Bytes kIcc = randomBytes(kNonceSize);
    // 卡片侧主动避免原样反射 Rnd.IFD；若随机碰撞则重新生成。
    while (constantTimeEqual(rndIcc, rndIfd)) {
        rndIcc = randomBytes(kNonceSize);
    }
    return createAuthPayload(rndIfd, kIfd, rndIcc, kIcc);
}

Bytes SeosCard::createAuthPayload(const Bytes& rndIfd, const Bytes& kIfd,
                                 const Bytes& rndIcc, const Bytes& kIcc) {
    if (constantTimeEqual(rndIcc, rndIfd)) {
        throw std::invalid_argument("card must not reflect Rnd.IFD as Rnd.ICC");
    }
    AuthPayload payload =
        buildAuthPayload(authKeys_, oid_, rndIfd, kIfd, rndIcc, kIcc);
    session_ = deriveSessionKeys(authKeys_, payload);
    channel_ = std::make_unique<SecureChannel>(session_.ksEnc, session_.ksMac,
                                               session_.sscInitial);
    authenticated_ = true;
    return encodeAuthPayload(payload);
}

Result<ProtectedRequest> SeosCard::openCommandFrame(const Bytes& frame) {
    if (!authenticated_ || channel_ == nullptr) {
        return Result<ProtectedRequest>::reject(Status::NotAuthenticated);
    }
    Bytes secureWire;
    Result<ApduHeader> headerResult = splitFrameHeader(frame, secureWire);
    if (!headerResult.ok()) {
        return Result<ProtectedRequest>::reject(headerResult.status());
    }
    Result<SecureMessage> decoded = decodeSecureMessage(secureWire);
    if (!decoded.ok()) {
        return Result<ProtectedRequest>::reject(decoded.status());
    }
    Result<Bytes> plaintext = channel_->open(headerResult.value(), decoded.value());
    if (!plaintext.ok()) {
        return Result<ProtectedRequest>::reject(plaintext.status());
    }
    return Result<ProtectedRequest>::ok(
        ProtectedRequest{headerResult.value(), plaintext.value()});
}

Bytes SeosCard::sealResponseFrame(const ProtectedRequest& request,
                                 const Bytes& responseData) {
    if (!authenticated_ || channel_ == nullptr) {
        throw std::runtime_error("card channel is not established");
    }
    ApduHeader responseHeader{kClaSecure, request.header.ins, kSwSuccess1, kSwSuccess2};
    Result<SecureMessage> sealed = channel_->seal(responseHeader, responseData);
    if (!sealed.ok()) {
        throw std::runtime_error("failed to seal card response");
    }
    return frameWithHeader(responseHeader, encodeSecureMessage(sealed.value()));
}

}  // namespace seos
