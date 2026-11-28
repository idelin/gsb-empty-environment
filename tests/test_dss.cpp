#include "mptcp/control.hpp"
#include "mptcp/dss.hpp"

#include "test_util.hpp"

#include <cstdint>
#include <vector>

namespace {

void test_exact_dss_layout() {
    mptcp::DssOption option{};
    option.has_data_ack = true;
    option.has_dsn = true;
    option.data_ack = 0x11223344ULL;
    option.dsn = 0x55667788ULL;
    option.ssn = 0x99AABBCCU;
    option.data_level_length = 1000U;

    const std::vector<std::uint8_t> wire = mptcp::encode_dss(option);
    const std::vector<std::uint8_t> expected{
        30U, 18U, 0x20U, 0x05U, 0x11U, 0x22U, 0x33U, 0x44U,
        0x55U, 0x66U, 0x77U, 0x88U, 0x99U, 0xAAU, 0xBBU, 0xCCU,
        0x03U, 0xE8U};
    CHECK(wire == expected);

    const mptcp::DssDecodeResult decoded = mptcp::decode_dss(wire);
    CHECK(decoded.ok());
    CHECK_EQ(decoded.consumed, wire.size());
    CHECK(decoded.option.has_data_ack);
    CHECK(!decoded.option.data_ack_64);
    CHECK(decoded.option.has_dsn);
    CHECK(!decoded.option.dsn_64);
    CHECK_EQ(decoded.option.data_ack, 0x11223344ULL);
    CHECK_EQ(decoded.option.dsn, 0x55667788ULL);
    CHECK_EQ(decoded.option.ssn, 0x99AABBCCU);
    CHECK_EQ(decoded.option.data_level_length, 1000U);
}

void test_64bit_and_checksum_roundtrip() {
    mptcp::DssOption option{};
    option.has_data_ack = true;
    option.data_ack_64 = true;
    option.has_dsn = true;
    option.dsn_64 = true;
    option.data_fin = true;
    option.data_ack = 0x0102030405060708ULL;
    option.dsn = 0xF0E0D0C0B0A09080ULL;
    option.ssn = 0x12345678U;
    option.data_level_length = 1U;
    option.has_checksum = true;

    const std::vector<std::uint8_t> payload = test_util::bytes("hello");
    option.checksum = mptcp::compute_dss_checksum(option, payload);
    CHECK(mptcp::verify_dss_checksum(option, payload));

    const std::vector<std::uint8_t> wire = mptcp::encode_dss(option);
    CHECK_EQ(wire[1], 28U);
    CHECK_EQ(wire[3], 0x1FU);

    const mptcp::DssDecodeResult decoded = mptcp::decode_dss(wire);
    CHECK(decoded.ok());
    CHECK(decoded.option.data_ack_64);
    CHECK(decoded.option.dsn_64);
    CHECK(decoded.option.data_fin);
    CHECK(decoded.option.has_checksum);
    CHECK_EQ(decoded.option.checksum, option.checksum);
    CHECK(mptcp::verify_dss_checksum(decoded.option, payload));

    const std::vector<std::uint8_t> corrupted = test_util::bytes("hellp");
    CHECK(!mptcp::verify_dss_checksum(decoded.option, corrupted));
}

void test_ack_only_and_mapping_only() {
    mptcp::DssOption ack{};
    ack.has_data_ack = true;
    ack.data_ack = 0xABCDEF01ULL;
    const std::vector<std::uint8_t> ack_wire = mptcp::encode_dss(ack);
    CHECK_EQ(ack_wire.size(), 8U);
    CHECK_EQ(ack_wire[3], 0x01U);
    const mptcp::DssDecodeResult ack_decoded = mptcp::decode_dss(ack_wire);
    CHECK(ack_decoded.ok());
    CHECK_EQ(ack_decoded.option.data_ack, 0xABCDEF01ULL);
    CHECK(!ack_decoded.option.has_dsn);

    mptcp::DssMapping mapping{};
    mapping.dsn = 42U;
    mapping.ssn = 7U;
    mapping.data_level_length = 120U;
    const mptcp::DssOption mapping_option =
        mptcp::make_dss_mapping(mapping);
    const std::vector<std::uint8_t> mapping_wire =
        mptcp::encode_dss(mapping_option);
    CHECK_EQ(mapping_wire.size(), 14U);
    const mptcp::DssDecodeResult mapping_decoded =
        mptcp::decode_dss(mapping_wire);
    CHECK(mapping_decoded.ok());
    CHECK_EQ(mapping_decoded.option.dsn, 42U);
    CHECK_EQ(mapping_decoded.option.ssn, 7U);
    CHECK_EQ(mapping_decoded.option.data_level_length, 120U);
}

void test_mixed_field_widths() {
    mptcp::DssOption wide_ack{};
    wide_ack.has_data_ack = true;
    wide_ack.data_ack_64 = true;
    wide_ack.has_dsn = true;
    wide_ack.data_ack = 0x0102030405060708ULL;
    wide_ack.dsn = 0x11223344U;
    wide_ack.ssn = 0x55667788U;
    wide_ack.data_level_length = 7U;
    std::vector<std::uint8_t> wire = mptcp::encode_dss(wide_ack);
    CHECK_EQ(wire.size(), 22U);
    mptcp::DssDecodeResult decoded = mptcp::decode_dss(wire);
    CHECK(decoded.ok());
    CHECK_EQ(decoded.option.data_ack, 0x0102030405060708ULL);
    CHECK_EQ(decoded.option.dsn, 0x11223344U);

    mptcp::DssOption wide_dsn{};
    wide_dsn.has_data_ack = true;
    wide_dsn.has_dsn = true;
    wide_dsn.dsn_64 = true;
    wide_dsn.data_ack = 0x99AABBCCU;
    wide_dsn.dsn = 0x8877665544332211ULL;
    wide_dsn.ssn = 0x01020304U;
    wide_dsn.data_level_length = 9U;
    wire = mptcp::encode_dss(wide_dsn);
    CHECK_EQ(wire.size(), 22U);
    decoded = mptcp::decode_dss(wire);
    CHECK(decoded.ok());
    CHECK_EQ(decoded.option.data_ack, 0x99AABBCCU);
    CHECK_EQ(decoded.option.dsn, 0x8877665544332211ULL);
}

void test_reserved_bits_roundtrip() {
    mptcp::DssOption option{};
    option.has_dsn = true;
    option.dsn = 1U;
    option.ssn = 2U;
    option.data_level_length = 3U;
    option.reserved = 0x0AU;
    option.reserved_flags = 0xA0U;

    const std::vector<std::uint8_t> wire = mptcp::encode_dss(option);
    CHECK_EQ(wire[2], 0x2AU);
    CHECK_EQ(wire[3], 0xA4U);
    const mptcp::DssDecodeResult decoded = mptcp::decode_dss(wire);
    CHECK(decoded.ok());
    CHECK_EQ(decoded.option.reserved, 0x0AU);
    CHECK_EQ(decoded.option.reserved_flags, 0xA0U);
    CHECK(mptcp::encode_dss(decoded.option) == wire);
}

void test_malformed_options() {
    CHECK(mptcp::decode_dss(std::vector<std::uint8_t>{30U}).status ==
          mptcp::DssDecodeStatus::Truncated);
    CHECK(mptcp::decode_dss(std::vector<std::uint8_t>{29U, 4U, 0x20U, 0U})
              .status == mptcp::DssDecodeStatus::WrongKind);
    CHECK(mptcp::decode_dss(std::vector<std::uint8_t>{30U, 4U, 0x10U, 0U})
              .status == mptcp::DssDecodeStatus::WrongSubtype);
    CHECK(mptcp::decode_dss(std::vector<std::uint8_t>{30U, 4U, 0x20U, 0U})
              .status == mptcp::DssDecodeStatus::BadLength);
    CHECK(mptcp::decode_dss(
              std::vector<std::uint8_t>{30U, 8U, 0x20U, 0x02U, 0U, 0U, 0U, 0U})
              .status == mptcp::DssDecodeStatus::InvalidFlags);
    CHECK(mptcp::decode_dss(
              std::vector<std::uint8_t>{30U, 14U, 0x20U, 0x04U, 0U, 0U, 0U, 1U,
                                        0U, 0U, 0U, 2U, 0U, 0U})
              .status == mptcp::DssDecodeStatus::Ok);
}

void test_control_options() {
    const std::vector<std::uint8_t> prio =
        mptcp::encode_mp_prio(mptcp::MpPrioOption{true});
    const std::vector<std::uint8_t> expected_prio{30U, 4U, 0x50U, 0x01U};
    CHECK(prio == expected_prio);
    const mptcp::MpPrioDecodeResult prio_decoded = mptcp::decode_mp_prio(prio);
    CHECK(prio_decoded.ok());
    CHECK(prio_decoded.option.backup);

    const std::vector<std::uint8_t> fail =
        mptcp::encode_mp_fail(mptcp::MpFailOption{0x0102030405060708ULL});
    CHECK_EQ(fail.size(), 12U);
    const mptcp::MpFailDecodeResult fail_decoded = mptcp::decode_mp_fail(fail);
    CHECK(fail_decoded.ok());
    CHECK_EQ(fail_decoded.option.data_ack, 0x0102030405060708ULL);
}

}  // namespace

int main() {
    test_exact_dss_layout();
    test_64bit_and_checksum_roundtrip();
    test_ack_only_and_mapping_only();
    test_mixed_field_widths();
    test_reserved_bits_roundtrip();
    test_malformed_options();
    test_control_options();
    return test_util::finish("test_dss");
}
