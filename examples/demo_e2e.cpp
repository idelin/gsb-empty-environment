// HID Seos 风格双向认证与安全报文通道端到端演示（仅依赖 C++17 标准库）。
// 运行：seos_demo
#include "seos/seos.hpp"

#include <cstdio>

using namespace seos;

namespace {

Bytes hex(const char* s) { return hexDecode(s); }

void printLine(const char* label, const Bytes& value) {
    std::printf("  %-22s %s\n", label, hexEncode(value).c_str());
}

int check(bool condition, const char* message) {
    if (!condition) {
        std::printf("  [DEMO FAIL] %s\n", message);
        return 1;
    }
    std::printf("  [ok] %s\n", message);
    return 0;
}

}  // namespace

int main() {
    std::printf("=== HID Seos mutual auth + secure messaging demo ===\n");

    const Bytes masterKey = hex("000102030405060708090a0b0c0d0e0f");
    const Bytes adfOid = hex("a000000116");
    const Bytes diversifier = hex("0102030405060708");

    SeosHost host(masterKey, adfOid, diversifier);
    SeosCard card(masterKey, adfOid, diversifier);

    // 第一步：读卡器发起挑战。
    Result<ReaderChallenge> challenge = host.beginAuthentication();
    if (!challenge.ok()) return 1;
    std::printf("[1] IFD challenge\n");
    printLine("Rnd.IFD", challenge->rndIfd);
    printLine("K.IFD", challenge->kIfd);

    // 第二步：卡片生成 Rnd.ICC/K.ICC 并组装大端双向认证载荷。
    Bytes authPayload = card.createAuthPayload(challenge->rndIfd, challenge->kIfd);
    std::printf("[2] ICC auth payload (%zu bytes)\n", authPayload.size());
    printLine("payload", authPayload);

    // 第三步：宿主解析、常量时间校验循环移位响应并派生会话密钥。
    Result<SessionKeys> session = host.authenticate(authPayload);
    if (!session.ok()) {
        std::printf("authentication rejected: %s\n", statusName(session.status()));
        return 1;
    }
    std::printf("[3] Mutual authentication established\n");
    printLine("KS_ENC", session->ksEnc);
    printLine("KS_MAC", session->ksMac);
    std::printf("  %-22s %016llx\n", "initial SSC",
                static_cast<unsigned long long>(session->sscInitial));

    int failures = 0;

    // 未认证的新宿主读取必须被状态机阻断。
    SeosHost curiousHost(masterKey, adfOid, diversifier);
    failures += check(curiousHost.readAttributeFrame(0x01).status() ==
                          Status::NotAuthenticated,
                      "read before auth -> NotAuthenticated");

    // 安全读取凭证属性。
    const std::uint8_t attributeId = 0x01;  // 例如持卡人凭证 ID
    Result<Bytes> readFrame = host.readAttributeFrame(attributeId);
    if (!readFrame.ok()) return 1;
    std::printf("[4] Secure READ attribute 0x%02x frame (%zu bytes)\n",
                attributeId, readFrame->size());

    Result<ProtectedRequest> request = card.openCommandFrame(readFrame.value());
    if (!request.ok()) {
        std::printf("card rejected command: %s\n", statusName(request.status()));
        return 1;
    }
    const Bytes credential = hex("4849442d53656f732d43726564656e7469616c");  // HID-Seos-Credential
    Bytes responseFrame = card.sealResponseFrame(request.value(), credential);
    Result<Bytes> response = host.receiveResponseFrame(responseFrame);
    failures += check(response.ok(), "secure response verified and decrypted");
    if (response.ok()) {
        printLine("credential attribute", response.value());
        failures += check(response.value() == credential, "credential content matches");
    }

    // 重放同一条命令必须被 SSC 单调机制阻断。
    failures += check(card.openCommandFrame(readFrame.value()).status() ==
                          Status::ReplayDetected,
                      "replayed secure command -> ReplayDetected");

    // 对一条新序号响应破坏 MAC：SSC 检查通过后在 CMAC 核验处失败，
    // 宿主统一返回不可区分的 SecureRejected（不泄露 MAC/填充差异）。
    Result<Bytes> readFrame2 = host.readAttributeFrame(0x02);
    Result<ProtectedRequest> request2 = card.openCommandFrame(readFrame2.value());
    Bytes responseFrame2 = card.sealResponseFrame(request2.value(), credential);
    Bytes tampered = responseFrame2;
    tampered.back() ^= 0x01;
    Result<Bytes> rejected = host.receiveResponseFrame(tampered);
    failures += check(!rejected.ok() && rejected.status() == Status::SecureRejected,
                      "tampered fresh response -> unified SecureRejected");
    Result<Bytes> response2 = host.receiveResponseFrame(responseFrame2);
    failures += check(response2.ok(), "untampered second response still accepted");

    // 反射 Rnd.IFD 的伪造载荷必须被阻断。
    CardKeys authKeys = deriveCardKeys(masterKey, adfOid, diversifier);
    AuthPayload reflected = buildAuthPayload(
        authKeys, adfOid, challenge->rndIfd, challenge->kIfd,
        challenge->rndIfd, challenge->kIfd);
    failures += check(host.authenticate(encodeAuthPayload(reflected)).status() ==
                          Status::ReflectionRejected,
                      "Rnd.IFD reflection -> ReflectionRejected");

    // 跨 ADF OID 串用密钥必须被阻断。
    const Bytes otherOid = hex("a000000117");
    CardKeys otherKeys = deriveCardKeys(masterKey, otherOid, diversifier);
    AuthPayload crossAdf = buildAuthPayload(
        otherKeys, otherOid, challenge->rndIfd, challenge->kIfd,
        hex("1112131415161718191a1b1c1d1e1f20"),
        hex("3132333435363738393a3b3c3d3e3f40"));
    SeosHost otherHost(masterKey, otherOid, diversifier);
    Result<ReaderChallenge> otherChallenge = otherHost.beginAuthentication();
    AuthPayload crossForOther = buildAuthPayload(
        otherKeys, otherOid, otherChallenge->rndIfd, otherChallenge->kIfd,
        hex("1112131415161718191a1b1c1d1e1f20"),
        hex("3132333435363738393a3b3c3d3e3f40"));
    failures += check(otherHost.authenticate(encodeAuthPayload(crossForOther)).ok(),
                      "same OID context authenticates");
    failures += check(host.authenticate(encodeAuthPayload(crossAdf)).status() ==
                          Status::CrossAdfRejected,
                      "cross-ADF key reuse -> CrossAdfRejected");

    std::printf("\n=== demo finished with %d failure(s) ===\n", failures);
    return failures == 0 ? 0 : 1;
}
