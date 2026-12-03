#include "test_crypto.hpp"
#include "test_framework.hpp"

namespace eapaka_test {

using namespace eapaka;

namespace {

FixedBytes<16> fixed16(const std::string& hex) {
    Bytes bytes = hex_decode(hex);
    FixedBytes<16> result{};
    std::copy(bytes.begin(), bytes.end(), result.begin());
    return result;
}

Bytes sample_challenge() {
    const FixedBytes<16> rand = fixed16("00112233445566778899aabbccddeeff");
    FixedBytes<16> autn{};
    for (std::size_t i = 0; i < autn.size(); ++i) autn[i] = static_cast<Byte>(0xa0 + i);

    FrameEncoder encoder(EapCode::Request, 0x21, AkaSubtype::Challenge);
    encoder.add_attribute(AttributeType::Rand, ByteView{rand});
    encoder.add_attribute(AttributeType::Autn, ByteView{autn});
    encoder.add_kdf_input("WLAN");
    encoder.add_kdf(1);
    encoder.add_kdf(2);
    encoder.add_mac_placeholder();
    return encoder.finish();
}

void patch_eap_length(Bytes& frame) {
    store_be16(frame.data() + 2, static_cast<std::uint16_t>(frame.size()));
}

}  // namespace

void run_codec_tests(TestRunner& runner) {
    {
        const Bytes frame = sample_challenge();
        ParsedFrame parsed;
        Status status = decode_frame(ByteView{frame}, parsed);
        TEST_CHECK_STATUS(runner, status);
        TEST_CHECK_EQ(runner, parsed.code, static_cast<Byte>(EapCode::Request));
        TEST_CHECK_EQ(runner, parsed.identifier, Byte{0x21});
        TEST_CHECK_EQ(runner, parsed.subtype, static_cast<Byte>(AkaSubtype::Challenge));
        TEST_CHECK_EQ(runner, parsed.eap_length, static_cast<std::uint16_t>(frame.size()));
        TEST_CHECK_EQ(runner, parsed.reserved, static_cast<std::uint16_t>(0));
        TEST_CHECK_EQ(runner, parsed.attributes.size(), 6U);
        TEST_CHECK(runner, parsed.wire == frame);

        TEST_CHECK(runner, parsed.rand() != nullptr);
        TEST_CHECK(runner, parsed.autn() != nullptr);
        TEST_CHECK(runner, parsed.mac() != nullptr);
        TEST_CHECK_EQ(runner, parsed.rand()->value.size(), 18U);
        TEST_CHECK(runner, all_zero(parsed.rand()->value.data() + 16, 2));
        TEST_CHECK_EQ(runner, parsed.mac()->value.size(), 18U);
        TEST_CHECK(runner, all_zero(parsed.mac()->value.data(), 16));

        Bytes network_name;
        TEST_CHECK_STATUS(runner, parse_kdf_input(ByteView{parsed.kdf_input()->value},
                                                   network_name));
        TEST_CHECK(runner, network_name == as_bytes("WLAN"));

        std::vector<std::uint16_t> kdfs;
        TEST_CHECK_STATUS(runner, parse_kdf_attributes(parsed, kdfs));
        TEST_CHECK(runner, kdfs == (std::vector<std::uint16_t>{1, 2}));
    }

    {
        const Bytes auts = hex_decode("0102030405060708090a0b0c0d0e");
        const Bytes sync = build_sync_failure_frame(7, ByteView{auts});
        ParsedFrame parsed;
        TEST_CHECK_STATUS(runner, decode_frame(ByteView{sync}, parsed));
        TEST_CHECK_EQ(runner, parsed.code, static_cast<Byte>(EapCode::Response));
        TEST_CHECK_EQ(runner, parsed.identifier, Byte{7});
        TEST_CHECK_EQ(runner, parsed.subtype, static_cast<Byte>(AkaSubtype::SyncFailure));
        TEST_CHECK_EQ(runner, parsed.auts()->value.size(), kAutsLength);
        TEST_CHECK(runner, parsed.auts()->value == auts);

        const Bytes client_error = build_client_error_frame(8, 3);
        ParsedFrame client_parsed;
        TEST_CHECK_STATUS(runner, decode_frame(ByteView{client_error}, client_parsed));
        TEST_CHECK_EQ(runner, client_parsed.subtype,
                      static_cast<Byte>(AkaSubtype::ClientError));
        TEST_CHECK_EQ(runner, load_be16(client_parsed.find(
                                              static_cast<Byte>(AttributeType::ClientErrorCode))
                                              ->value.data()),
                      static_cast<std::uint16_t>(3));

        const Bytes notification = build_notification_frame(9, 0x1234);
        ParsedFrame notification_parsed;
        TEST_CHECK_STATUS(runner, decode_frame(ByteView{notification}, notification_parsed));
        TEST_CHECK_EQ(runner, notification_parsed.subtype,
                      static_cast<Byte>(AkaSubtype::Notification));
        TEST_CHECK_EQ(runner,
                      load_be16(notification_parsed.find(
                                    static_cast<Byte>(AttributeType::Notification))
                                    ->value.data()),
                      static_cast<std::uint16_t>(0x1234));

        const Bytes reject = build_reject_frame(10);
        ParsedFrame reject_parsed;
        TEST_CHECK_STATUS(runner, decode_frame(ByteView{reject}, reject_parsed));
        TEST_CHECK_EQ(runner, reject_parsed.subtype, static_cast<Byte>(AkaSubtype::Reject));
        TEST_CHECK_EQ(runner, reject.size(), kEapAkaHeaderSize);
    }

    {
        Bytes bad_type = sample_challenge();
        bad_type[4] = 0x17;
        ParsedFrame parsed;
        Status status = decode_frame(ByteView{bad_type}, parsed);
        TEST_CHECK(!status.ok());
        TEST_CHECK_EQ(runner, status.code, Error::UnsupportedEapType);
    }

    {
        Bytes bad_length = sample_challenge();
        bad_length[3] = static_cast<Byte>(bad_length[3] ^ 0xff);
        ParsedFrame parsed;
        Status status = decode_frame(ByteView{bad_length}, parsed);
        TEST_CHECK_EQ(runner, status.code, Error::EapLengthMismatch);
    }

    {
        Bytes reserved = sample_challenge();
        reserved[6] = 1;
        ParsedFrame parsed;
        Status status = decode_frame(ByteView{reserved}, parsed);
        TEST_CHECK_EQ(runner, status.code, Error::ReservedNonZero);
    }

    {
        Bytes with_extra = sample_challenge();
        with_extra.push_back(0);
        ParsedFrame parsed;
        Status status = decode_frame(ByteView{with_extra}, parsed);
        TEST_CHECK_EQ(runner, status.code, Error::EapLengthMismatch);
    }

    {
        Bytes truncated = sample_challenge();
        ParsedFrame original;
        TEST_CHECK_STATUS(runner, decode_frame(ByteView{truncated}, original));
        truncated.resize(truncated.size() - 1);
        patch_eap_length(truncated);
        ParsedFrame parsed;
        Status status = decode_frame(ByteView{truncated}, parsed);
        TEST_CHECK(!status.ok());
        TEST_CHECK(status.code == Error::TruncatedAttribute ||
                   status.code == Error::InvalidAttributeLength);
    }

    {
        Bytes bad_padding = sample_challenge();
        ParsedFrame original;
        TEST_CHECK_STATUS(runner, decode_frame(ByteView{bad_padding}, original));
        const std::size_t rand_padding_offset =
            original.rand()->offset + 2 + kRandLength;
        bad_padding[rand_padding_offset] = 0x01;
        ParsedFrame parsed;
        Status status = decode_frame(ByteView{bad_padding}, parsed);
        TEST_CHECK_EQ(runner, status.code, Error::NonZeroPadding);
    }

    {
        const FixedBytes<16> rand = fixed16("ffffffffffffffffffffffffffffffff");
        FrameEncoder encoder(EapCode::Request, 1, AkaSubtype::Challenge);
        encoder.add_attribute(AttributeType::Rand, ByteView{rand});
        encoder.add_attribute(AttributeType::Rand, ByteView{rand});
        const Bytes duplicate = encoder.finish();
        ParsedFrame parsed;
        Status status = decode_frame(ByteView{duplicate}, parsed);
        TEST_CHECK_EQ(runner, status.code, Error::DuplicateProtectedAttribute);
    }

    {
        const FixedBytes<32> empty_digest = sha256(ByteView{});
        TEST_CHECK(hex_encode(ByteView{empty_digest}) ==
                   "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");

        const FixedBytes<32> hmac_digest = test_hmac_sha256(
            ByteView{as_bytes("key")},
            ByteView{as_bytes("The quick brown fox jumps over the lazy dog")});
        TEST_CHECK(hex_encode(ByteView{hmac_digest}) ==
                   "f7bc83f430538424b13298e6aa6fb143ef4d59a14946175997479dbc2d1a3cd8");
    }
}

}  // namespace eapaka_test
