#include "test_framework.hpp"

#include "seos/seos.hpp"

using namespace seos;

namespace {

Bytes h(const std::string& hex) { return hexDecode(hex); }

const Bytes kKsEnc = h("00112233445566778899aabbccddeeff");
const Bytes kKsMac = h("ffeeddccbbaa99887766554433221100");
const ApduHeader kReadHeader{kClaSecure, kInsReadAttribute, 0x01, 0x00};

SecureMessage craftMessageWithPadding(const Bytes& ksEnc, const Bytes& ksMac,
                                      std::uint64_t ssc, const ApduHeader& header,
                                      const Bytes& cbcInput, const Bytes& iv) {
    const Aes128 encAes(ksEnc);
    Bytes ciphertext = aesCbcEncryptBlocks(encAes, iv.data(), cbcInput);
    SecureMessage message;
    message.ssc = ssc;
    message.dataObject = concatBytes({iv, ciphertext});
    Bytes macInput = concatBytes({be64Bytes(ssc), header.encode(), message.dataObject});
    message.mac = aesCmac(ksMac, macInput);
    return message;
}

}  // namespace

SEOS_TEST(channel_seal_open_roundtrip_all_lengths) {
    SecureChannel channel(kKsEnc, kKsMac, 0x1000);

    for (std::size_t length = 0; length <= 100; ++length) {
        Bytes plain(length);
        for (std::size_t i = 0; i < length; ++i) {
            plain[i] = static_cast<std::uint8_t>(i ^ (length & 0xFF));
        }
        Result<SecureMessage> sealed = channel.seal(kReadHeader, plain);
        CHECK(sealed.ok());
        const SecureMessage& message = sealed.value();
        CHECK_EQ(message.ssc, UINT64_C(0x1000) + length);  // 每次 seal 严格递增
        CHECK_EQ(message.mac.size(), 16U);
        CHECK(message.dataObject.size() >= 32U);

        Result<Bytes> opened = channel.open(kReadHeader, message);
        CHECK(opened.ok());
        CHECK(constantTimeEqual(opened.value(), plain));
    }
    CHECK_EQ(channel.nextTxSsc(), UINT64_C(0x1000) + 101);
}

SEOS_TEST(channel_wire_codec_roundtrip) {
    SecureChannel channel(kKsEnc, kKsMac, 42);
    Result<SecureMessage> sealed = channel.seal(kReadHeader, h("01020304"));
    CHECK(sealed.ok());
    const Bytes wire = encodeSecureMessage(sealed.value());
    Result<SecureMessage> decoded = decodeSecureMessage(wire);
    CHECK(decoded.ok());
    CHECK_EQ(decoded.value().ssc, sealed.value().ssc);
    CHECK(constantTimeEqual(decoded.value().dataObject, sealed.value().dataObject));
    CHECK(constantTimeEqual(decoded.value().mac, sealed.value().mac));

    Result<Bytes> opened = channel.openWire(kReadHeader, wire);
    CHECK(opened.ok());
    CHECK_EQ(hexEncode(opened.value()), "01020304");

    CHECK_EQ(decodeSecureMessage(Bytes(wire.begin(), wire.begin() + 8)).status(),
             Status::MalformedPayload);
    Bytes badMagic = wire;
    badMagic[0] ^= 0xFF;
    CHECK_EQ(decodeSecureMessage(badMagic).status(), Status::MalformedPayload);
}

SEOS_TEST(channel_ssc_rollback_and_replay_are_blocked) {
    SecureChannel channel(kKsEnc, kKsMac, 100);
    Result<SecureMessage> first = channel.seal(kReadHeader, h("aabb"));
    CHECK(first.ok());

    // 首次接收 ssc=100 成功。
    CHECK(channel.open(kReadHeader, first.value()).ok());
    CHECK(channel.hasAcceptedRx());
    CHECK_EQ(channel.lastAcceptedRxSsc(), 100U);

    // 重放同一旧报文（相同 SSC）-> ReplayDetected。
    CHECK_EQ(channel.open(kReadHeader, first.value()).status(),
             Status::ReplayDetected);

    // SSC 回退（更小序号）-> SscRollback；SSC 检查先于 MAC，标签随意。
    SecureMessage rolledBack = first.value();
    rolledBack.ssc = 99;
    CHECK_EQ(channel.open(kReadHeader, rolledBack).status(), Status::SscRollback);

    SecureMessage farBehind = first.value();
    farBehind.ssc = 0;
    CHECK_EQ(channel.open(kReadHeader, farBehind).status(), Status::SscRollback);

    // 新的递增序号但 MAC 错误 -> MacInvalid（证明序号通过后仍有完整性校验）。
    SecureMessage freshBadMac = first.value();
    freshBadMac.ssc = 101;
    freshBadMac.mac[0] ^= 0x01;
    CHECK_EQ(channel.open(kReadHeader, freshBadMac).status(), Status::MacInvalid);

    // 合法的下一条报文（seal 产生 ssc=101）可正常打开，计数器推进。
    Result<SecureMessage> second = channel.seal(kReadHeader, h("ccdd"));
    CHECK_EQ(second.value().ssc, 101U);
    CHECK(channel.open(kReadHeader, second.value()).ok());
    CHECK_EQ(channel.lastAcceptedRxSsc(), 101U);
}

SEOS_TEST(channel_mac_binds_header_and_ciphertext) {
    SecureChannel channel(kKsEnc, kKsMac, 7);
    Result<SecureMessage> sealed = channel.seal(kReadHeader, h("deadbeef"));
    CHECK(sealed.ok());

    // 使用错误指令头核验 -> CMAC 输入不同 -> MacInvalid。
    const ApduHeader wrongHeader{kClaSecure, kInsWriteAttribute, 0x01, 0x00};
    CHECK_EQ(channel.open(wrongHeader, sealed.value()).status(), Status::MacInvalid);

    // 翻转 MAC 字节 -> MacInvalid。
    SecureMessage badMac = sealed.value();
    badMac.mac[5] ^= 0x01;
    CHECK_EQ(channel.open(kReadHeader, badMac).status(), Status::MacInvalid);

    // 翻转密文/IV 数据对象字节（不重算 MAC）-> MacInvalid。
    SecureMessage tamperedData = sealed.value();
    tamperedData.dataObject[20] ^= 0x02;
    CHECK_EQ(channel.open(kReadHeader, tamperedData).status(), Status::MacInvalid);
}

SEOS_TEST(channel_invalid_padding_with_valid_mac_reports_padding_error) {
    // 用正确密钥构造一条 MAC 合法但 CBC 明文不符合 7816-4 填充的报文，
    // 接收方必须走到去填充校验并返回 PaddingInvalid。
    const Bytes iv = h("000102030405060708090a0b0c0d0e0f");
    const Bytes badCbcInput(32, 0x00);  // 全零：不存在 0x80 填充标记
    SecureMessage message =
        craftMessageWithPadding(kKsEnc, kKsMac, 5, kReadHeader, badCbcInput, iv);

    SecureChannel channel(kKsEnc, kKsMac, 0);
    CHECK_EQ(channel.open(kReadHeader, message).status(), Status::PaddingInvalid);

    // 块形状错误的数据对象 -> PaddingInvalid/Malformed 语义拒绝。
    SecureMessage shortObject = message;
    shortObject.dataObject = Bytes(20, 0x00);  // IV16 + 4 字节，非块对齐
    CHECK_EQ(channel.open(kReadHeader, shortObject).status(), Status::PaddingInvalid);
}

SEOS_TEST(channel_independent_iv_makes_identical_plaintext_distinct) {
    SecureChannel channel(kKsEnc, kKsMac, 0);
    const Bytes plain = h("0001020304050607");
    Result<SecureMessage> a = channel.seal(kReadHeader, plain);
    Result<SecureMessage> b = channel.seal(kReadHeader, plain);
    CHECK(a.ok() && b.ok());
    CHECK(a.value().ssc != b.value().ssc);
    CHECK(!constantTimeEqual(a.value().dataObject, b.value().dataObject));
    CHECK(!constantTimeEqual(a.value().mac, b.value().mac));
    CHECK(channel.open(kReadHeader, a.value()).ok());
    CHECK(channel.open(kReadHeader, b.value()).ok());
}
