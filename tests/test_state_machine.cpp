#include "test_framework.hpp"

#include "seos/seos.hpp"

#include <memory>

using namespace seos;

namespace {

Bytes h(const std::string& hex) { return hexDecode(hex); }

const Bytes kMaster = h("000102030405060708090a0b0c0d0e0f");
const Bytes kOidA = h("a000000116");
const Bytes kOidB = h("a000000117");
const Bytes kDiv = h("0102030405060708");
const Bytes kRndIcc = h("1112131415161718191a1b1c1d1e1f20");
const Bytes kKIfd = h("4142434445464748494a4b4c4d4e4f50");

struct Pair {
    std::unique_ptr<SeosHost> host;
    std::unique_ptr<SeosCard> card;
};

Pair establishPair(const Bytes& oid = kOidA) {
    auto host = std::make_unique<SeosHost>(kMaster, oid, kDiv);
    Result<ReaderChallenge> challenge = host->beginAuthentication();
    CHECK(challenge.ok());
    auto card = std::make_unique<SeosCard>(kMaster, oid, kDiv);
    Bytes payload = card->createAuthPayload(challenge->rndIfd, challenge->kIfd);
    Result<SessionKeys> auth = host->authenticate(payload);
    CHECK(auth.ok());
    CHECK_EQ(host->state(), HostState::Authenticated);
    return Pair{std::move(host), std::move(card)};
}

// 用指定 SSC 与通道密钥构造一帧合法安全响应（辅助回退/错误注入）。
Bytes craftResponseFrame(const SessionKeys& session, std::uint8_t ins,
                         std::uint64_t ssc, const Bytes& plaintext) {
    const ApduHeader header{kClaSecure, ins, kSwSuccess1, kSwSuccess2};
    SecureChannel channel(session.ksEnc, session.ksMac, ssc);
    Result<SecureMessage> sealed = channel.seal(header, plaintext);
    CHECK(sealed.ok());
    return concatBytes({header.encode(), encodeSecureMessage(sealed.value())});
}

}  // namespace

SEOS_TEST(state_machine_blocks_protected_access_before_authentication) {
    SeosHost host(kMaster, kOidA, kDiv);
    CHECK_EQ(host.state(), HostState::Idle);

    CHECK_EQ(host.readAttributeFrame(0x01).status(), Status::NotAuthenticated);
    CHECK_EQ(host.writeAttributeFrame(0x02, h("aabb")).status(),
             Status::NotAuthenticated);
    CHECK_EQ(host.openResponseFrameDetailed(Bytes{0x53, 0x4d}).status(),
             Status::NotAuthenticated);
    CHECK_EQ(host.receiveResponseFrame(h("00")).status(), Status::NotAuthenticated);

    // 卡片侧未完成认证同样拒绝打开命令。
    SeosCard card(kMaster, kOidA, kDiv);
    CHECK(!card.authenticated());
    CHECK_EQ(card.openCommandFrame(h("00000000")).status(),
             Status::NotAuthenticated);
}

SEOS_TEST(e2e_mutual_auth_secure_read_write_and_monotonic_ssc) {
    Pair pair = establishPair();
    SeosHost& host = *pair.host;
    SeosCard& card = *pair.card;
    const std::uint64_t s0 = host.sessionKeys().sscInitial;

    // 连续 6 次属性读取：命令与响应的 SSC 都必须从 s0 起严格递增。
    for (int i = 0; i < 6; ++i) {
        const std::uint8_t attributeId = static_cast<std::uint8_t>(0x10 + i);
        Result<Bytes> command = host.readAttributeFrame(attributeId);
        CHECK(command.ok());

        Result<ProtectedRequest> request = card.openCommandFrame(command.value());
        CHECK(request.ok());
        CHECK_EQ(request->header.cla, kClaSecure);
        CHECK_EQ(request->header.ins, kInsReadAttribute);
        CHECK_EQ(request->header.p1, attributeId);
        CHECK(request->data.empty());  // 读请求无数据对象

        Result<SecureMessage> commandMessage =
            decodeSecureMessage(Bytes(command->begin() + 4, command->end()));
        CHECK(commandMessage.ok());
        CHECK_EQ(commandMessage->ssc, s0 + static_cast<std::uint64_t>(i));

        Bytes attributeValue =
            concatBytes({h("4849442d53656f73"), Bytes(1, static_cast<std::uint8_t>(i))});
        Bytes responseFrame = card.sealResponseFrame(request.value(), attributeValue);

        Result<SecureMessage> responseMessage =
            decodeSecureMessage(Bytes(responseFrame.begin() + 4, responseFrame.end()));
        CHECK(responseMessage.ok());
        CHECK_EQ(responseMessage->ssc, s0 + static_cast<std::uint64_t>(i));

        Result<Bytes> opened = host.receiveResponseFrame(responseFrame);
        CHECK(opened.ok());
        CHECK(constantTimeEqual(opened.value(), attributeValue));
    }

    // 凭证属性写入：密文数据对象必须被卡片正确解密且内容一致。
    const Bytes writeData = h("0102030405060708090a0b0c");
    Result<Bytes> writeCommand = host.writeAttributeFrame(0x20, writeData);
    CHECK(writeCommand.ok());
    Result<ProtectedRequest> writeRequest = card.openCommandFrame(writeCommand.value());
    CHECK(writeRequest.ok());
    CHECK_EQ(writeRequest->header.ins, kInsWriteAttribute);
    CHECK_EQ(writeRequest->header.p1, 0x20);
    CHECK(constantTimeEqual(writeRequest->data, writeData));

    const Bytes writeAck = h("9000");
    Bytes writeResponse = card.sealResponseFrame(writeRequest.value(), writeAck);
    Result<Bytes> writeOpened = host.receiveResponseFrame(writeResponse);
    CHECK(writeOpened.ok());
    CHECK(constantTimeEqual(writeOpened.value(), writeAck));

    // 写入之后序号继续单调推进（第 7 条命令/响应）。
    Result<SecureMessage> writeMessage =
        decodeSecureMessage(Bytes(writeCommand->begin() + 4, writeCommand->end()));
    CHECK_EQ(writeMessage->ssc, s0 + 6U);
}

SEOS_TEST(state_machine_replays_and_ssc_rollback_blocked) {
    Pair pair = establishPair();
    SeosHost& host = *pair.host;
    SeosCard& card = *pair.card;
    const std::uint64_t s0 = host.sessionKeys().sscInitial;

    Bytes commandFrame = host.readAttributeFrame(0x01).value();
    Result<ProtectedRequest> request = card.openCommandFrame(commandFrame);
    CHECK(request.ok());

    Bytes responseFrame = card.sealResponseFrame(request.value(), h("0102"));
    CHECK(host.openResponseFrameDetailed(responseFrame).ok());

    // 重放旧命令帧到卡片 -> 重复 SSC -> ReplayDetected。
    CHECK_EQ(card.openCommandFrame(commandFrame).status(), Status::ReplayDetected);

    // 重放旧响应帧到宿主 -> ReplayDetected。
    CHECK_EQ(host.openResponseFrameDetailed(responseFrame).status(),
             Status::ReplayDetected);

    // 用会话密钥构造 SSC 回退报文（MAC 合法）-> SscRollback。
    Bytes rollbackFrame =
        craftResponseFrame(host.sessionKeys(), kInsReadAttribute, s0 - 1, h("aa"));
    CHECK_EQ(host.openResponseFrameDetailed(rollbackFrame).status(),
             Status::SscRollback);

    // 远低于当前序号的旧计数器同样阻断。
    Bytes ancientFrame =
        craftResponseFrame(host.sessionKeys(), kInsReadAttribute, 0, h("aa"));
    CHECK_EQ(host.openResponseFrameDetailed(ancientFrame).status(),
             Status::SscRollback);

    // 被拒报文不得推进接收计数器：下一帧合法序号仍可通过。
    Bytes nextCommand = host.readAttributeFrame(0x02).value();
    Result<ProtectedRequest> nextRequest = card.openCommandFrame(nextCommand);
    CHECK(nextRequest.ok());
    Bytes nextResponse = card.sealResponseFrame(nextRequest.value(), h("03"));
    CHECK(host.openResponseFrameDetailed(nextResponse).ok());
}

SEOS_TEST(state_machine_reflection_and_cross_adf_rejected_at_host) {
    // 1) Rnd.IFD 原样反射必须在宿主状态机被拒，且不得进入已认证态。
    SeosHost reflectionHost(kMaster, kOidA, kDiv);
    Result<ReaderChallenge> challenge = reflectionHost.beginAuthentication();
    CHECK(challenge.ok());
    CardKeys keysA = deriveCardKeys(kMaster, kOidA, kDiv);

    AuthPayload reflected = buildAuthPayload(
        keysA, kOidA, challenge->rndIfd, challenge->kIfd,
        challenge->rndIfd, challenge->kIfd);
    CHECK_EQ(reflectionHost.authenticate(encodeAuthPayload(reflected)).status(),
             Status::ReflectionRejected);
    CHECK_EQ(reflectionHost.state(), HostState::PendingChallenge);
    CHECK_EQ(reflectionHost.readAttributeFrame(0x01).status(),
             Status::NotAuthenticated);

    // 2) 跨 ADF OID 的凭证密钥上下文必须被拒。
    SeosHost hostA(kMaster, kOidA, kDiv);
    Result<ReaderChallenge> challengeA = hostA.beginAuthentication();
    CHECK(challengeA.ok());
    CardKeys keysB = deriveCardKeys(kMaster, kOidB, kDiv);
    AuthPayload crossAdf = buildAuthPayload(
        keysB, kOidB, challengeA->rndIfd, challengeA->kIfd, kRndIcc, kKIfd);
    CHECK_EQ(hostA.authenticate(encodeAuthPayload(crossAdf)).status(),
             Status::CrossAdfRejected);
    CHECK_EQ(hostA.state(), HostState::PendingChallenge);

    // 3) 响应标签被篡改 -> AuthenticationFailed。
    AuthPayload tampered = buildAuthPayload(
        keysA, kOidA, challengeA->rndIfd, challengeA->kIfd, kRndIcc, kKIfd);
    tampered.respIfd[0] ^= 0x01;
    CHECK_EQ(hostA.authenticate(encodeAuthPayload(tampered)).status(),
             Status::AuthenticationFailed);

    // 4) 失败后使用同一挑战提交正确载荷仍可完成认证（状态机可恢复，
    //    但任何一次错误载荷都不会建立会话）。
    AuthPayload correct = buildAuthPayload(
        keysA, kOidA, challengeA->rndIfd, challengeA->kIfd, kRndIcc, kKIfd);
    CHECK(hostA.authenticate(encodeAuthPayload(correct)).ok());
    CHECK_EQ(hostA.state(), HostState::Authenticated);
    CHECK(hostA.readAttributeFrame(0x09).ok());
}

SEOS_TEST(cross_adf_session_channels_cannot_interoperate) {
    SeosHost hostA(kMaster, kOidA, kDiv);
    Result<ReaderChallenge> challenge = hostA.beginAuthentication();
    CHECK(challenge.ok());

    SeosCard cardA(kMaster, kOidA, kDiv);
    CHECK(hostA.authenticate(cardA.createAuthPayload(
                               challenge->rndIfd, challenge->kIfd, kRndIcc, kKIfd))
              .ok());

    // OID-B 卡片用同一读卡器挑战建立另一套会话密钥。
    SeosCard cardB(kMaster, kOidB, kDiv);
    Bytes payloadB = cardB.createAuthPayload(
        challenge->rndIfd, challenge->kIfd, kRndIcc, kKIfd);
    CHECK(cardB.authenticated());

    Bytes commandA = hostA.readAttributeFrame(0x01).value();
    CHECK(cardA.openCommandFrame(commandA).ok());

    // OID-B 通道打开 OID-A 安全报文：SSC 层面无历史可拦，
    // 但 KS_MAC 不同 -> CMAC 失败，证明跨 ADF 密钥不可串用。
    CHECK_EQ(cardB.openCommandFrame(commandA).status(), Status::MacInvalid);

    // OID-A 宿主同样拒绝 OID-B 认证载荷。
    CHECK_EQ(hostA.authenticate(payloadB).status(), Status::CrossAdfRejected);
}

SEOS_TEST(unified_rejection_makes_mac_and_padding_failures_indistinguishable) {
    Pair pair = establishPair();
    SeosHost& host = *pair.host;
    SeosCard& card = *pair.card;
    const SessionKeys session = host.sessionKeys();
    const std::uint64_t s0 = session.sscInitial;

    // 先完成一次合法响应交换，推进宿主接收序号到 s0。
    Bytes command = host.readAttributeFrame(0x01).value();
    ProtectedRequest request = card.openCommandFrame(command).value();
    Bytes goodResponse = card.sealResponseFrame(request, h("4142"));
    CHECK(host.receiveResponseFrame(goodResponse).ok());

    const ApduHeader responseHeader{kClaSecure, kInsReadAttribute,
                                   kSwSuccess1, kSwSuccess2};

    // 情形 A：MAC 被破坏（序号新鲜，排除 SSC 干扰）。
    SecureChannel macCraft(session.ksEnc, session.ksMac, s0 + 100);
    SecureMessage macMessage = macCraft.seal(responseHeader, h("010203")).value();
    Bytes macWire = encodeSecureMessage(macMessage);
    macWire.back() ^= 0x01;  // 翻转 MAC 最后一字节
    Bytes macTamperedFrame = concatBytes({responseHeader.encode(), macWire});
    CHECK_EQ(host.openResponseFrameDetailed(macTamperedFrame).status(),
             Status::MacInvalid);
    Result<Bytes> unifiedMac = host.receiveResponseFrame(macTamperedFrame);
    CHECK_EQ(unifiedMac.status(), Status::SecureRejected);

    // 情形 B：MAC 合法，但 CBC 明文不符合 ISO/IEC 7816-4 填充。
    const Bytes iv = h("00112233445566778899aabbccddeeff");
    const Bytes badCbcInput(32, 0x00);
    const Aes128 encAes(session.ksEnc);
    Bytes badCiphertext = aesCbcEncryptBlocks(encAes, iv.data(), badCbcInput);
    SecureMessage badPaddingMessage;
    badPaddingMessage.ssc = s0 + 101;
    badPaddingMessage.dataObject = concatBytes({iv, badCiphertext});
    Bytes macInput = concatBytes(
        {be64Bytes(badPaddingMessage.ssc), responseHeader.encode(),
         badPaddingMessage.dataObject});
    badPaddingMessage.mac = aesCmac(session.ksMac, macInput);
    Bytes badPaddingFrame =
        concatBytes({responseHeader.encode(), encodeSecureMessage(badPaddingMessage)});
    CHECK_EQ(host.openResponseFrameDetailed(badPaddingFrame).status(),
             Status::PaddingInvalid);
    Result<Bytes> unifiedPadding = host.receiveResponseFrame(badPaddingFrame);
    CHECK_EQ(unifiedPadding.status(), Status::SecureRejected);

    // 情形 C：结构截断帧。
    Result<Bytes> unifiedTruncated =
        host.receiveResponseFrame(Bytes{0x53, 0x4d, 0x53});
    CHECK_EQ(unifiedTruncated.status(), Status::SecureRejected);

    // 统一边界返回完全相同的拒绝状态与状态文本，调用方无法区分
    // MAC 失败 / 解密后填充错误 / 帧畸形，杜绝填充预言机。
    CHECK_EQ(unifiedMac.status(), unifiedPadding.status());
    CHECK_EQ(statusName(unifiedMac.status()), statusName(unifiedPadding.status()));
    CHECK_EQ(statusName(unifiedMac.status()), "SecureRejected");
    CHECK(!unifiedMac.ok() && !unifiedPadding.ok());

    // 被攻击/拒绝的报文不推进计数器，后续合法业务交换不受影响。
    Bytes nextCommand = host.readAttributeFrame(0x02).value();
    ProtectedRequest nextRequest = card.openCommandFrame(nextCommand).value();
    Bytes nextResponse = card.sealResponseFrame(nextRequest, h("09"));
    Result<Bytes> recovered = host.receiveResponseFrame(nextResponse);
    CHECK(recovered.ok());
    CHECK_EQ(hexEncode(recovered.value()), "09");
}
