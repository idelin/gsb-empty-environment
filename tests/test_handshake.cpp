#include "test_framework.hpp"

#include "seos/seos.hpp"

using namespace seos;

namespace {

Bytes h(const std::string& hex) { return hexDecode(hex); }

const Bytes kMaster = h("000102030405060708090a0b0c0d0e0f");
const Bytes kOid = h("a000000116");
const Bytes kOidB = h("a000000117");
const Bytes kDiv = h("0102030405060708");

const Bytes kRndIcc = h("1112131415161718191a1b1c1d1e1f20");
const Bytes kRndIfd = h("2122232425262728292a2b2c2d2e2f30");
const Bytes kKIcc = h("3132333435363738393a3b3c3d3e3f40");
const Bytes kKIfd = h("4142434445464748494a4b4c4d4e4f50");

AuthPayload fixedPayload() {
    return buildAuthPayload(deriveCardKeys(kMaster, kOid, kDiv), kOid,
                            kRndIfd, kKIfd, kRndIcc, kKIcc);
}

}  // namespace

SEOS_TEST(handshake_pinned_shifted_responses_and_session_keys) {
    const AuthPayload payload = fixedPayload();

    // 循环移位后的双向响应固定回归值。
    CHECK_EQ(hexEncode(payload.respIcc), "c208eb6cdd95c620b7b95d79cac7b0c0");
    CHECK_EQ(hexEncode(payload.respIfd), "2a75ce015032b74e52d7fcbdff8b4f6d");

    const SessionKeys session = deriveSessionKeys(
        deriveCardKeys(kMaster, kOid, kDiv), payload);
    CHECK_EQ(hexEncode(session.ksEnc), "4393f5d7b36a7702bf9b0d44503920f3");
    CHECK_EQ(hexEncode(session.ksMac), "10c3aa698818e47677e8841089b6ec5b");
    CHECK_EQ(session.sscInitial, UINT64_C(0x5d5456ac9c99e515));
    CHECK(session.ksEnc != session.ksMac);
}

SEOS_TEST(handshake_wire_codec_big_endian_roundtrip_and_rejects) {
    const AuthPayload payload = fixedPayload();
    const Bytes wire = encodeAuthPayload(payload);

    CHECK(wire.size() == 7 + kOid.size() + 6 * 16);
    CHECK(wire[0] == 0x53 && wire[1] == 0x45 && wire[2] == 0x4f && wire[3] == 0x53);
    CHECK(wire[4] == 0x01);
    CHECK_EQ(getBe16(wire.data() + 5), static_cast<std::uint16_t>(kOid.size()));

    Result<AuthPayload> decoded = decodeAuthPayload(wire);
    CHECK(decoded.ok());
    const AuthPayload& back = decoded.value();
    CHECK(constantTimeEqual(back.oid, payload.oid));
    CHECK(constantTimeEqual(back.rndIcc, payload.rndIcc));
    CHECK(constantTimeEqual(back.rndIfd, payload.rndIfd));
    CHECK(constantTimeEqual(back.kIcc, payload.kIcc));
    CHECK(constantTimeEqual(back.kIfd, payload.kIfd));
    CHECK(constantTimeEqual(back.respIcc, payload.respIcc));
    CHECK(constantTimeEqual(back.respIfd, payload.respIfd));

    // 截断 / 坏魔数 / 坏版本 / 多余字节均按畸形载荷拒绝。
    CHECK_EQ(decodeAuthPayload(Bytes(wire.begin(), wire.begin() + 10)).status(),
             Status::MalformedPayload);
    Bytes badMagic = wire;
    badMagic[0] = 0x00;
    CHECK_EQ(decodeAuthPayload(badMagic).status(), Status::MalformedPayload);
    Bytes badVersion = wire;
    badVersion[4] = 0x02;
    CHECK_EQ(decodeAuthPayload(badVersion).status(), Status::MalformedPayload);
    Bytes trailing = wire;
    trailing.push_back(0x00);
    CHECK_EQ(decodeAuthPayload(trailing).status(), Status::MalformedPayload);
}

SEOS_TEST(handshake_verify_accepts_valid_bundle) {
    const Bytes wire = encodeAuthPayload(fixedPayload());
    Result<SessionKeys> result = verifyAuthWire(kMaster, kOid, kDiv, wire);
    CHECK(result.ok());
    CHECK_EQ(hexEncode(result->ksEnc), "4393f5d7b36a7702bf9b0d44503920f3");
    CHECK_EQ(hexEncode(result->ksMac), "10c3aa698818e47677e8841089b6ec5b");
    CHECK_EQ(result->sscInitial, UINT64_C(0x5d5456ac9c99e515));

    const CardKeys keys = deriveCardKeys(kMaster, kOid, kDiv);
    Result<SessionKeys> core = verifyAuthPayload(keys, kOid, fixedPayload());
    CHECK(core.ok());
}

SEOS_TEST(handshake_constant_time_response_checks_detect_tampering) {
    const CardKeys keys = deriveCardKeys(kMaster, kOid, kDiv);

    AuthPayload tamperedIcc = fixedPayload();
    tamperedIcc.respIcc[0] ^= 0x01;
    CHECK_EQ(verifyAuthPayload(keys, kOid, tamperedIcc).status(),
             Status::AuthenticationFailed);

    AuthPayload tamperedIfd = fixedPayload();
    tamperedIfd.respIfd[15] ^= 0xFF;
    CHECK_EQ(verifyAuthPayload(keys, kOid, tamperedIfd).status(),
             Status::AuthenticationFailed);

    // 篡改转录中的随机数但不重算响应 -> 标签绑定失败。
    AuthPayload tamperedTranscript = fixedPayload();
    tamperedTranscript.rndIcc[3] ^= 0x10;
    CHECK_EQ(verifyAuthPayload(keys, kOid, tamperedTranscript).status(),
             Status::AuthenticationFailed);

    // 不做循环移位、直接放原始 CMAC 标签也必须被拒（移位校验真实生效）。
    AuthPayload rawInsteadOfShifted = fixedPayload();
    rawInsteadOfShifted.respIcc =
        rotateLeft128(rawInsteadOfShifted.respIcc, 128 - kRotationIccBits);
    CHECK_EQ(verifyAuthPayload(keys, kOid, rawInsteadOfShifted).status(),
             Status::AuthenticationFailed);
}

SEOS_TEST(handshake_blocks_rnd_ifd_reflection) {
    const CardKeys keys = deriveCardKeys(kMaster, kOid, kDiv);

    // 卡片把 Rnd.IFD 原样当作 Rnd.ICC 反射（其余字段正常计算）。
    AuthPayload reflected =
        buildAuthPayload(keys, kOid, kRndIfd, kKIfd, kRndIfd, kKIcc);
    CHECK(constantTimeEqual(reflected.rndIcc, reflected.rndIfd));
    CHECK_EQ(verifyAuthPayload(keys, kOid, reflected).status(),
             Status::ReflectionRejected);

    // 线上载荷路径同样阻断。
    const Bytes wire = encodeAuthPayload(reflected);
    CHECK_EQ(verifyAuthWire(kMaster, kOid, kDiv, wire).status(),
             Status::ReflectionRejected);
}

SEOS_TEST(handshake_blocks_cross_adf_oid_key_reuse) {
    const CardKeys keysA = deriveCardKeys(kMaster, kOid, kDiv);
    const CardKeys keysB = deriveCardKeys(kMaster, kOidB, kDiv);

    // OID-B 上下文生成的载荷交给 OID-A 校验：OID 绑定直接拒绝。
    AuthPayload payloadB =
        buildAuthPayload(keysB, kOidB, kRndIfd, kKIfd, kRndIcc, kKIcc);
    CHECK_EQ(verifyAuthPayload(keysA, kOid, payloadB).status(),
             Status::CrossAdfRejected);

    // 即便线上载荷 OID 字段与目标一致，使用错误 OID 派生的密钥也无法通过
    // 转录标签校验（OID 同时进入 CMAC 输入与密钥派生）。
    AuthPayload wrongKeyContext = payloadB;
    wrongKeyContext.oid = kOid;  // 仅改声明 OID，响应仍是 OID-B 转录下算出
    CHECK_EQ(verifyAuthPayload(keysA, kOid, wrongKeyContext).status(),
             Status::AuthenticationFailed);

    // 便捷入口：OID-A 宿主解析 OID-B 载荷 -> CrossAdf。
    const Bytes wireB = encodeAuthPayload(payloadB);
    CHECK_EQ(verifyAuthWire(kMaster, kOid, kDiv, wireB).status(),
             Status::CrossAdfRejected);

    // 两套上下文派生的会话密钥必然不同。
    SessionKeys sessionA = deriveSessionKeys(keysA, fixedPayload());
    SessionKeys sessionB = deriveSessionKeys(keysB, payloadB);
    CHECK(!constantTimeEqual(sessionA.ksEnc, sessionB.ksEnc));
    CHECK(!constantTimeEqual(sessionA.ksMac, sessionB.ksMac));
    CHECK(sessionA.sscInitial != sessionB.sscInitial);
}

SEOS_TEST(handshake_session_derivation_is_transcript_bound) {
    const CardKeys keys = deriveCardKeys(kMaster, kOid, kDiv);
    const SessionKeys first = deriveSessionKeys(keys, fixedPayload());

    AuthPayload changedContribution = fixedPayload();
    changedContribution.kIcc[0] ^= 0x01;
    const SessionKeys second = deriveSessionKeys(keys, changedContribution);
    CHECK(!constantTimeEqual(first.ksEnc, second.ksEnc));
    CHECK(!constantTimeEqual(first.ksMac, second.ksMac));
    CHECK(first.sscInitial != second.sscInitial);

    const SessionKeys repeat = deriveSessionKeys(keys, fixedPayload());
    CHECK(constantTimeEqual(repeat.ksEnc, first.ksEnc));
    CHECK(constantTimeEqual(repeat.ksMac, first.ksMac));
    CHECK_EQ(repeat.sscInitial, first.sscInitial);
}
