#include "calypso/apdu.hpp"

#include "test_framework.hpp"

using namespace calypso;

TEST(command_apdu_read_short_frame_exact_bytes) {
    CommandApdu command;
    command.cla = 0x80;
    command.ins = Ins::kReadRecord;
    command.p1 = 0x01;
    command.p2 = 0x10;
    command.le = 32;

    const Bytes frame = command.encode();
    CHECK_EQ(hexEncode(frame), std::string("80b2011020"));

    const CommandApdu decoded = CommandApdu::decode(frame);
    CHECK_EQ(decoded.cla, Byte{0x80});
    CHECK_EQ(decoded.ins, Ins::kReadRecord);
    CHECK_EQ(decoded.p1, Byte{0x01});
    CHECK_EQ(decoded.p2, Byte{0x10});
    CHECK(decoded.data.empty());
    CHECK(decoded.le.has_value());
    CHECK_EQ(*decoded.le, 32U);
}

TEST(command_apdu_data_lc_and_le) {
    CommandApdu command;
    command.cla = 0x80;
    command.ins = Ins::kUpdateRecord;
    command.p1 = 0x02;
    command.p2 = 0x20;
    command.data = {0x01, 0x02, 0x03, 0x04};
    command.le = 256;

    const Bytes frame = command.encode();
    CHECK_EQ(hexEncode(frame), std::string("80dc0220040102030400"));

    const CommandApdu decoded = CommandApdu::decode(frame);
    CHECK_EQ(decoded.data, Bytes({0x01, 0x02, 0x03, 0x04}));
    CHECK(decoded.le.has_value());
    CHECK_EQ(*decoded.le, 256U);
}

TEST(command_apdu_case_one_and_case_two) {
    CommandApdu case_one;
    case_one.ins = Ins::kAbortSecureSession;
    CHECK_EQ(hexEncode(case_one.encode()), std::string("808c0000"));
    CHECK(CommandApdu::decode(case_one.encode()).le == std::nullopt);

    CommandApdu case_two;
    case_two.ins = Ins::kReadRecord;
    case_two.p1 = 1;
    case_two.p2 = 1;
    case_two.le = 256;
    const Bytes frame = case_two.encode();
    CHECK_EQ(hexEncode(frame), std::string("80b2010100"));
    CHECK_EQ(*CommandApdu::decode(frame).le, 256U);
}

TEST(response_apdu_codec_and_status) {
    const ResponseApdu success{{0x10, 0x20, 0x30}, Sw::kOk};
    const Bytes frame = success.encode();
    CHECK_EQ(hexEncode(frame), std::string("1020309000"));
    const ResponseApdu decoded = ResponseApdu::decode(frame);
    CHECK_EQ(decoded.data, Bytes({0x10, 0x20, 0x30}));
    CHECK_EQ(decoded.sw, Sw::kOk);
    CHECK(decoded.success());

    const ResponseApdu failure{{}, Sw::kSecurityStatusNotSatisfied};
    CHECK_EQ(hexEncode(failure.encode()), std::string("6982"));
    CHECK(!ResponseApdu::decode(failure.encode()).success());
}

TEST(apdu_truncation_and_inconsistent_lengths_rejected) {
    CHECK_THROWS_CODE(CommandApdu::decode(Bytes{0x80, 0xB2}), ErrorCode::TruncatedApdu);
    CHECK_THROWS_CODE(ResponseApdu::decode(Bytes{0x90}), ErrorCode::TruncatedApdu);

    const Bytes declared_lc_five_but_two_data{0x80, 0xDC, 0x01, 0x20, 0x05, 0x01, 0x02};
    CHECK_THROWS_CODE(CommandApdu::decode(declared_lc_five_but_two_data),
                      ErrorCode::TruncatedApdu);

    const Bytes trailing_bytes{0x80, 0xDC, 0x01, 0x20, 0x01, 0x41, 0x00, 0x01};
    CHECK_THROWS_CODE(CommandApdu::decode(trailing_bytes), ErrorCode::TruncatedApdu);

    CHECK_THROWS_CODE(ResponseApdu::decode(Bytes{}), ErrorCode::TruncatedApdu);
}

TEST(extended_lc_command_roundtrip) {
    CommandApdu command;
    command.ins = Ins::kUpdateRecord;
    command.p1 = 3;
    command.p2 = 0x20;
    command.data = Bytes(300, 0x5A);

    const Bytes frame = command.encode();
    CHECK_EQ(frame.size(), 4U + 3U + 300U);
    CHECK_EQ(frame[4], 0x00);
    CHECK_EQ(frame[5], 0x01);
    CHECK_EQ(frame[6], 0x2C);

    const CommandApdu decoded = CommandApdu::decode(frame);
    CHECK(decoded.extended_lc);
    CHECK_EQ(decoded.data.size(), 300U);
    CHECK_EQ(decoded.data[0], Byte{0x5A});
    CHECK_EQ(decoded.data[299], Byte{0x5A});
}

TEST(extended_le_only_roundtrip) {
    CommandApdu command;
    command.ins = Ins::kReadRecord;
    command.p1 = 1;
    command.p2 = 0x20;
    command.le = 300;
    command.extended_le = true;

    const Bytes frame = command.encode();
    CHECK_EQ(hexEncode(frame), std::string("80b2012000012c"));
    const CommandApdu decoded = CommandApdu::decode(frame);
    CHECK(decoded.extended_le);
    CHECK(decoded.le.has_value());
    CHECK_EQ(*decoded.le, 300U);
}

TEST(extended_lc_with_short_le_roundtrip) {
    CommandApdu command;
    command.ins = Ins::kReadRecord;
    command.data = Bytes(256, 0x11);
    command.le = 32;
    const Bytes frame = command.encode();
    const CommandApdu decoded = CommandApdu::decode(frame);
    CHECK(decoded.extended_lc);
    CHECK_EQ(decoded.data.size(), 256U);
    CHECK(decoded.le.has_value());
    CHECK_EQ(*decoded.le, 32U);
}
