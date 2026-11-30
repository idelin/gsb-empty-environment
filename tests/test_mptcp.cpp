#include "mptcp/mptcp.hpp"

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const char* expression, int line)
{
    if (!condition) {
        std::cerr << "FAIL line " << line << ": " << expression << '\n';
        ++failures;
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

std::vector<std::uint8_t> bytes(const char* text)
{
    std::vector<std::uint8_t> result;
    for (const char* cursor = text; *cursor != '\0'; ++cursor) {
        result.push_back(static_cast<std::uint8_t>(*cursor));
    }
    return result;
}

mptcp::rfc8684::DssOption mapping_option(std::uint64_t dsn,
                                         std::uint32_t ssn,
                                         std::size_t payload_size,
                                         bool data_fin = false)
{
    mptcp::rfc8684::DssOption option;
    option.data_sequence_present = true;
    option.data_sequence_64 = true;
    option.data_sequence_number = dsn;
    option.subflow_sequence_number = ssn;
    option.data_fin = data_fin;
    const std::size_t level_length = payload_size + (data_fin ? 1U : 0U);
    option.data_level_length = static_cast<std::uint16_t>(level_length);
    return option;
}

void add_checksum(mptcp::rfc8684::DssOption& option,
                  const std::uint8_t* payload,
                  std::size_t payload_size)
{
    option.checksum_present = true;
    option.checksum = mptcp::rfc8684::dss_checksum(
        option.data_sequence_number, option.subflow_sequence_number,
        option.data_level_length, payload, payload_size);
}

mptcp::ReceiveResult receive_text(mptcp::ConnectionReassembler& engine,
                                  std::uint32_t subflow,
                                  mptcp::rfc8684::DssOption option,
                                  const std::string& text,
                                  bool add_valid_checksum = false)
{
    const std::vector<std::uint8_t> payload = bytes(text.c_str());
    if (add_valid_checksum) {
        add_checksum(option, payload.data(), payload.size());
    }
    return engine.receive(subflow, option, payload.data(), payload.size());
}

std::string delivered_text(const mptcp::ReceiveResult& result)
{
    std::string text;
    text.reserve(result.delivered.size());
    for (std::uint8_t value : result.delivered) {
        text.push_back(static_cast<char>(value));
    }
    return text;
}

void test_dss_binary_codec()
{
    mptcp::rfc8684::DssOption option;
    option.data_fin = true;
    option.data_ack_present = true;
    option.data_ack = UINT64_C(0x11223344);
    option.data_sequence_present = true;
    option.data_sequence_64 = true;
    option.data_sequence_number = UINT64_C(0x0102030405060708);
    option.subflow_sequence_number = UINT32_C(0x0A0B0C0D);
    option.data_level_length = 0x0102U;
    option.checksum_present = true;
    option.checksum = 0xBEEFU;

    const auto encoded = mptcp::rfc8684::encode_dss(option);
    CHECK(encoded.ok());
    const std::vector<std::uint8_t> expected = {
        30U, 24U, 0x20U, 0x1EU,
        0x11U, 0x22U, 0x33U, 0x44U,
        0x01U, 0x02U, 0x03U, 0x04U, 0x05U, 0x06U, 0x07U, 0x08U,
        0x0AU, 0x0BU, 0x0CU, 0x0DU,
        0x01U, 0x02U,
        0xBEU, 0xEFU
    };
    CHECK(encoded.bytes == expected);

    const auto decoded = mptcp::rfc8684::decode_dss(encoded.bytes);
    CHECK(decoded.ok());
    CHECK(decoded.consumed == 24U);
    CHECK(decoded.option.data_fin);
    CHECK(decoded.option.data_ack_present);
    CHECK(!decoded.option.data_ack_64);
    CHECK(decoded.option.data_ack == UINT64_C(0x11223344));
    CHECK(decoded.option.data_sequence_64);
    CHECK(decoded.option.data_sequence_number ==
          UINT64_C(0x0102030405060708));
    CHECK(decoded.option.subflow_sequence_number == UINT32_C(0x0A0B0C0D));
    CHECK(decoded.option.data_level_length == 0x0102U);
    CHECK(decoded.option.checksum_present);
    CHECK(decoded.option.checksum == 0xBEEFU);

    mptcp::rfc8684::DssOption option32;
    option32.data_ack_present = true;
    option32.data_ack = 7U;
    option32.data_sequence_present = true;
    option32.data_sequence_number = 9U;
    option32.subflow_sequence_number = 11U;
    option32.data_level_length = 3U;
    const auto encoded32 = mptcp::rfc8684::encode_dss(option32);
    CHECK(encoded32.ok());
    CHECK(encoded32.bytes.size() == 18U);
    CHECK(encoded32.bytes[3] == 0x06U);
    const auto decoded32 = mptcp::rfc8684::decode_dss(encoded32.bytes);
    CHECK(decoded32.ok());
    CHECK(!decoded32.option.data_ack_64);
    CHECK(!decoded32.option.data_sequence_64);
    CHECK(decoded32.option.data_ack == 7U);
    CHECK(decoded32.option.data_sequence_number == 9U);

    mptcp::rfc8684::DssOption maximum;
    maximum.data_fin = true;
    maximum.data_ack_present = true;
    maximum.data_ack_64 = true;
    maximum.data_ack = 1U;
    maximum.data_sequence_present = true;
    maximum.data_sequence_64 = true;
    maximum.data_sequence_number = 100U;
    maximum.subflow_sequence_number = 50U;
    maximum.data_level_length = 1U;
    maximum.checksum_present = true;
    maximum.checksum = 2U;
    const auto encoded_maximum = mptcp::rfc8684::encode_dss(maximum);
    CHECK(encoded_maximum.ok());
    CHECK(encoded_maximum.bytes.size() == 28U);
    CHECK((encoded_maximum.bytes[3] & 0x1FU) == 0x1FU);
    CHECK(mptcp::rfc8684::decode_dss(encoded_maximum.bytes).ok());

    const std::vector<std::uint8_t> short_option = {30U, 30U, 0x20U, 0U};
    const auto truncated = mptcp::rfc8684::decode_dss(short_option);
    CHECK(!truncated.ok());
    CHECK(truncated.error == mptcp::rfc8684::CodecError::truncated);

    const std::vector<std::uint8_t> wrong_kind = {31U, 4U, 0x20U, 0x02U};
    const auto bad_kind = mptcp::rfc8684::decode_dss(wrong_kind);
    CHECK(bad_kind.error == mptcp::rfc8684::CodecError::invalid_kind);

    const std::vector<std::uint8_t> reserved = {30U, 4U, 0x21U, 0x02U};
    const auto bad_reserved = mptcp::rfc8684::decode_dss(reserved);
    CHECK(bad_reserved.error ==
          mptcp::rfc8684::CodecError::reserved_bits_nonzero);

    mptcp::rfc8684::DssOption bad_flags;
    bad_flags.data_ack_64 = true;
    bad_flags.data_ack = 1U;
    CHECK(!mptcp::rfc8684::encode_dss(bad_flags).ok());
}

void test_checksum_algorithm()
{
    const std::vector<std::uint8_t> payload = bytes("payload");
    const std::vector<std::uint8_t> pseudo =
        mptcp::rfc8684::dss_checksum_pseudo_header(
            UINT64_C(0x0102030405060708), UINT32_C(0x11121314), 7U);
    CHECK(pseudo.size() == 16U);
    CHECK(pseudo[0] == 0x01U);
    CHECK(pseudo[7] == 0x08U);
    CHECK(pseudo[8] == 0x11U);
    CHECK(pseudo[11] == 0x14U);
    CHECK(pseudo[12] == 0x00U);
    CHECK(pseudo[13] == 0x07U);
    CHECK(pseudo[14] == 0x00U);
    CHECK(pseudo[15] == 0x00U);

    const std::uint16_t checksum = mptcp::rfc8684::dss_checksum(
        UINT64_C(0x0102030405060708), UINT32_C(0x11121314), 7U,
        payload.data(), payload.size());
    const std::vector<std::uint8_t> canonical = {
        0x00U, 0x01U, 0xF2U, 0x03U, 0xF4U, 0xF5U, 0xF6U, 0xF7U
    };
    CHECK(mptcp::rfc8684::rfc1071_checksum(canonical.data(),
                                           canonical.size()) == 0x220DU);
    CHECK(checksum != 0U);

    mptcp::rfc8684::DssOption option =
        mapping_option(0x0102030405060708ULL, 0x11121314U, 7U);
    option.checksum_present = true;
    option.checksum = checksum;
    CHECK(mptcp::rfc8684::dss_checksum_matches(option, payload.data(),
                                               payload.size()));

    const std::vector<std::uint8_t> altered = bytes("payloaX");
    CHECK(!mptcp::rfc8684::dss_checksum_matches(option, altered.data(),
                                                altered.size()));
}

void test_three_subflow_stitching()
{
    mptcp::ConnectionReassembler engine({}, 100U);
    CHECK(engine.add_subflow(1U));
    CHECK(engine.add_subflow(2U));
    CHECK(engine.add_subflow(3U));

    auto result = receive_text(engine, 1U,
                               mapping_option(100U, 1000U, 3U), "abc");
    CHECK(result.ok());
    CHECK(delivered_text(result) == "abc");
    CHECK(result.data_ack == 103U);

    result = receive_text(engine, 2U, mapping_option(109U, 500U, 3U), "ghi");
    CHECK(result.ok());
    CHECK(result.delivered.empty());
    CHECK(result.data_ack == 103U);

    result = receive_text(engine, 3U, mapping_option(103U, 900U, 3U), "def");
    CHECK(result.ok());
    CHECK(delivered_text(result) == "def");
    CHECK(result.data_ack == 106U);

    result = receive_text(engine, 1U,
                          mapping_option(106U, 1003U, 3U), "mno");
    CHECK(result.ok());
    CHECK(delivered_text(result) == "mnoghi");
    CHECK(result.data_ack == 112U);
}

void test_reinjection_dedup_and_conflict()
{
    mptcp::ConnectionReassembler engine;
    CHECK(engine.add_subflow(1U));
    CHECK(engine.add_subflow(2U));

    auto result = receive_text(engine, 1U,
                               mapping_option(0U, 10U, 6U), "abcdef");
    CHECK(result.ok());
    CHECK(delivered_text(result) == "abcdef");
    CHECK(result.data_ack == 6U);

    result = receive_text(engine, 2U, mapping_option(2U, 20U, 4U), "cdef");
    CHECK(result.ok());
    CHECK(result.delivered.empty());
    CHECK(result.data_ack == 6U);

    result = receive_text(engine, 2U, mapping_option(2U, 20U, 4U), "cXef");
    CHECK(!result.ok());
    CHECK(result.error == mptcp::ReceiveError::data_conflict);
    CHECK(result.delivered.empty());
    CHECK(result.data_ack == 6U);
}

void test_same_subflow_mapping_conflict()
{
    mptcp::ConnectionReassembler engine;
    CHECK(engine.add_subflow(1U));
    CHECK(engine.add_subflow(2U));

    auto result = receive_text(engine, 1U,
                               mapping_option(0U, 10U, 4U), "aaaa");
    CHECK(result.ok());
    CHECK(result.data_ack == 4U);

    result = receive_text(engine, 1U, mapping_option(2U, 12U, 2U), "aa");
    CHECK(result.ok());
    CHECK(result.delivered.empty());
    CHECK(result.data_ack == 4U);

    result = receive_text(engine, 1U, mapping_option(10U, 12U, 2U), "zz");
    CHECK(!result.ok());
    CHECK(result.error == mptcp::ReceiveError::mapping_conflict);
    CHECK(result.subflow_reset);
    CHECK(result.subflow_closed);
    CHECK(!engine.subflow_active(1U));
    CHECK(engine.subflow_active(2U));
    CHECK(engine.active_subflow_count() == 1U);
    CHECK(result.data_ack == 4U);
}

void test_checksum_failure_mp_fail()
{
    mptcp::ConnectionReassembler engine({true, 8U * 1024U * 1024U,
                                         1024U * 1024U, 1024U * 1024U});
    CHECK(engine.add_subflow(1U));
    CHECK(engine.add_subflow(2U));

    auto result = receive_text(
        engine, 1U, mapping_option(0U, 100U, 3U), "abc", true);
    CHECK(result.ok());
    CHECK(delivered_text(result) == "abc");
    CHECK(result.data_ack == 3U);

    auto bad = mapping_option(3U, 200U, 3U);
    const std::vector<std::uint8_t> payload = bytes("def");
    add_checksum(bad, payload.data(), payload.size());
    bad.checksum = static_cast<std::uint16_t>(bad.checksum ^ 0xFFFFU);
    result = engine.receive(2U, bad, payload.data(), payload.size());
    CHECK(!result.ok());
    CHECK(result.error == mptcp::ReceiveError::checksum_failure);
    CHECK(result.checksum_mismatch);
    CHECK(result.mp_fail);
    CHECK(result.mp_fail_option.data_sequence_number == 3U);
    CHECK(result.mp_fail_bytes.size() == 12U);
    CHECK(result.subflow_reset);
    CHECK(result.subflow_closed);
    CHECK(!engine.subflow_active(2U));
    CHECK(engine.subflow_active(1U));
    CHECK(result.data_ack == 3U);
    CHECK(result.delivered.empty());

    const auto encoded_fail =
        mptcp::rfc8684::encode_mp_fail(result.mp_fail_option);
    CHECK(encoded_fail.ok());
    const auto decoded_fail =
        mptcp::rfc8684::decode_mp_fail(encoded_fail.bytes);
    CHECK(decoded_fail.ok());
    CHECK(decoded_fail.option.data_sequence_number == 3U);

    result = receive_text(
        engine, 1U, mapping_option(3U, 103U, 3U), "def", true);
    CHECK(result.ok());
    CHECK(delivered_text(result) == "def");
    CHECK(result.data_ack == 6U);
}

void test_single_subflow_checksum_fallback()
{
    mptcp::ConnectionReassembler engine({true, 8U * 1024U * 1024U,
                                         1024U * 1024U, 1024U * 1024U});
    CHECK(engine.add_subflow(1U));

    auto bad = mapping_option(0U, 700U, 5U);
    const std::vector<std::uint8_t> hello = bytes("hello");
    add_checksum(bad, hello.data(), hello.size());
    bad.checksum = static_cast<std::uint16_t>(bad.checksum ^ 0xFFFFU);
    auto result = engine.receive(1U, bad, hello.data(), hello.size());
    CHECK(result.ok());
    CHECK(result.checksum_mismatch);
    CHECK(!result.mp_fail);
    CHECK(result.entered_infinite_mapping);
    CHECK(engine.infinite_mapping());
    CHECK(engine.infinite_subflow() == 1U);
    CHECK(delivered_text(result) == "hello");
    CHECK(result.data_ack == 5U);
    CHECK(engine.subflow_active(1U));

    const std::vector<std::uint8_t> world = bytes("world");
    result = engine.receive_infinite(1U, 705U, world.data(), world.size());
    CHECK(result.ok());
    CHECK(delivered_text(result) == "world");
    CHECK(result.data_ack == 10U);
}

void test_explicit_infinite_mapping()
{
    mptcp::ConnectionReassembler engine;
    CHECK(engine.add_subflow(1U));

    mptcp::rfc8684::DssOption infinite =
        mapping_option(0U, 42U, 0U);
    infinite.data_level_length = 0U;
    const std::vector<std::uint8_t> abc = bytes("abc");
    auto result = engine.receive(1U, infinite, abc.data(), abc.size());
    CHECK(result.ok());
    CHECK(result.entered_infinite_mapping);
    CHECK(engine.infinite_mapping());
    CHECK(delivered_text(result) == "abc");
    CHECK(result.data_ack == 3U);

    const std::vector<std::uint8_t> def = bytes("def");
    result = engine.receive_infinite(1U, 45U, def.data(), def.size());
    CHECK(result.ok());
    CHECK(delivered_text(result) == "def");
    CHECK(result.data_ack == 6U);
}

void test_data_fin_exact_boundary()
{
    mptcp::ConnectionReassembler engine({}, 80U);
    CHECK(engine.add_subflow(1U));
    auto option = mapping_option(80U, 400U, 10U, true);
    auto result = receive_text(engine, 1U, option, "0123456789");
    CHECK(result.ok());
    CHECK(delivered_text(result) == "0123456789");
    CHECK(result.data_ack == 91U);
    CHECK(result.connection_state == mptcp::ConnectionState::close_wait);
    CHECK(engine.connection_state() == mptcp::ConnectionState::close_wait);
    CHECK(engine.subflow(1U).has_data_fin);
    CHECK(engine.subflow(1U).data_fin_dsn == 90U);

    result = receive_text(engine, 1U, option, "0123456789");
    CHECK(result.ok());
    CHECK(result.delivered.empty());
    CHECK(result.data_ack == 91U);
    CHECK(result.connection_state == mptcp::ConnectionState::close_wait);

    mptcp::ConnectionReassembler gap_engine;
    CHECK(gap_engine.add_subflow(1U));
    CHECK(gap_engine.add_subflow(2U));
    result = receive_text(gap_engine, 1U,
                          mapping_option(0U, 10U, 5U), "abcde");
    CHECK(result.ok());
    CHECK(result.data_ack == 5U);

    result = receive_text(gap_engine, 1U,
                          mapping_option(10U, 15U, 1U, true), "k");
    CHECK(result.ok());
    CHECK(result.delivered.empty());
    CHECK(result.data_ack == 5U);
    CHECK(result.connection_state == mptcp::ConnectionState::open);

    result = receive_text(gap_engine, 2U,
                          mapping_option(5U, 200U, 5U), "fghij");
    CHECK(result.ok());
    CHECK(delivered_text(result) == "fghijk");
    CHECK(result.data_ack == 12U);
    CHECK(result.connection_state == mptcp::ConnectionState::close_wait);

    mptcp::ConnectionReassembler bare_fin({}, 5U);
    CHECK(bare_fin.add_subflow(1U));
    const mptcp::rfc8684::DssOption fin_only =
        mapping_option(5U, 20U, 0U, true);
    result = bare_fin.receive(1U, fin_only, nullptr, 0U);
    CHECK(result.ok());
    CHECK(result.delivered.empty());
    CHECK(result.data_ack == 6U);
    CHECK(result.connection_state == mptcp::ConnectionState::close_wait);
}

void test_subflow_sequence_wrap()
{
    mptcp::ConnectionReassembler engine;
    CHECK(engine.add_subflow(1U));

    auto result = receive_text(
        engine, 1U, mapping_option(0U, UINT32_C(0xFFFFFFFE), 4U), "abcd");
    CHECK(result.ok());
    CHECK(result.extended_subflow_sequence ==
          ((UINT64_C(1) << 32U) | UINT64_C(0xFFFFFFFE)));
    CHECK(delivered_text(result) == "abcd");
    CHECK(result.data_ack == 4U);

    result = receive_text(engine, 1U, mapping_option(4U, 2U, 4U), "efgh");
    CHECK(result.ok());
    CHECK(result.extended_subflow_sequence ==
          ((UINT64_C(2) << 32U) | UINT64_C(2)));
    CHECK(delivered_text(result) == "efgh");
    CHECK(result.data_ack == 8U);
}

void test_address_lifecycle()
{
    mptcp::AddressRegistry registry;
    mptcp::AddressInfo info;
    info.address_id = 7U;
    info.address = {192U, 168U, 0U, 2U};
    info.port_present = true;
    info.port = 8080U;
    info.role = mptcp::AddressRole::remote;
    CHECK(registry.add(info) == mptcp::AddressUpdate::added);
    CHECK(registry.add(info) == mptcp::AddressUpdate::already_exists);
    CHECK(registry.size(mptcp::AddressRole::remote) == 1U);
    CHECK(registry.find(mptcp::AddressRole::remote, 7U) != nullptr);

    info.address = {192U, 168U, 0U, 3U};
    CHECK(registry.add(info) == mptcp::AddressUpdate::updated);
    CHECK(registry.find(mptcp::AddressRole::remote, 7U)->address[3] == 3U);
    CHECK(registry.remove(mptcp::AddressRole::remote, 7U) ==
          mptcp::AddressUpdate::removed);
    CHECK(registry.find(mptcp::AddressRole::remote, 7U) == nullptr);
    CHECK(registry.remove(mptcp::AddressRole::remote, 7U) ==
          mptcp::AddressUpdate::not_found);
    CHECK(registry.add(info) == mptcp::AddressUpdate::added);

    mptcp::rfc8684::AddAddrOption add;
    add.echo = true;
    add.address_id = 9U;
    add.address = {10U, 20U, 30U, 40U};
    add.port_present = true;
    add.port = 443U;
    const auto encoded = mptcp::rfc8684::encode_add_addr(add);
    CHECK(encoded.ok());
    CHECK(encoded.bytes.size() == 10U);
    const auto decoded = mptcp::rfc8684::decode_add_addr(encoded.bytes);
    CHECK(decoded.ok());
    CHECK(decoded.option.echo);
    CHECK(decoded.option.address_id == 9U);
    CHECK(decoded.option.address == add.address);
    CHECK(decoded.option.port_present);
    CHECK(decoded.option.port == 443U);

    mptcp::rfc8684::AddAddrOption add6;
    add6.address_id = 11U;
    add6.address = {
        0x20U, 0x01U, 0x02U, 0x03U, 0x04U, 0x05U, 0x06U, 0x07U,
        0x08U, 0x09U, 0x0AU, 0x0BU, 0x0CU, 0x0DU, 0x0EU, 0x0FU
    };
    const auto encoded6 = mptcp::rfc8684::encode_add_addr(add6);
    CHECK(encoded6.ok());
    const auto decoded6 = mptcp::rfc8684::decode_add_addr(encoded6.bytes);
    CHECK(decoded6.ok());
    CHECK(decoded6.option.address == add6.address);

    mptcp::rfc8684::RemoveAddrOption remove;
    remove.address_ids = {1U, 2U, 3U};
    const auto encoded_remove = mptcp::rfc8684::encode_remove_addr(remove);
    CHECK(encoded_remove.ok());
    const auto decoded_remove =
        mptcp::rfc8684::decode_remove_addr(encoded_remove.bytes);
    CHECK(decoded_remove.ok());
    CHECK(decoded_remove.option.address_ids == remove.address_ids);
}

void test_bounded_buffers()
{
    mptcp::ReassemblyConfig config;
    config.delivered_history_bytes = 16U;
    config.max_buffered_bytes = 4096U;
    config.mapping_history_bytes = 4096U;
    mptcp::ConnectionReassembler engine(config);
    CHECK(engine.add_subflow(1U));

    std::string payload;
    payload.reserve(64U);
    for (std::size_t index = 0U; index < 64U; ++index) {
        payload.push_back(static_cast<char>('a' + (index % 26U)));
    }
    auto result = receive_text(engine, 1U,
                               mapping_option(0U, 0U, payload.size()),
                               payload);
    CHECK(result.ok());
    CHECK(result.delivered.size() == 64U);
    CHECK(result.data_ack == 64U);
    CHECK(engine.buffered_bytes() <= 16U);

    mptcp::ReassemblyConfig limited_config;
    limited_config.max_buffered_bytes = 8U;
    limited_config.delivered_history_bytes = 0U;
    mptcp::ConnectionReassembler limited(limited_config);
    CHECK(limited.add_subflow(1U));
    result = receive_text(limited, 1U, mapping_option(0U, 0U, 10U),
                          "0123456789");
    CHECK(!result.ok());
    CHECK(result.error == mptcp::ReceiveError::buffer_limit);
    CHECK(result.data_ack == 0U);
}

} // namespace

int main()
{
    test_dss_binary_codec();
    test_checksum_algorithm();
    test_three_subflow_stitching();
    test_reinjection_dedup_and_conflict();
    test_same_subflow_mapping_conflict();
    test_checksum_failure_mp_fail();
    test_single_subflow_checksum_fallback();
    test_explicit_infinite_mapping();
    test_data_fin_exact_boundary();
    test_subflow_sequence_wrap();
    test_address_lifecycle();
    test_bounded_buffers();

    if (failures != 0) {
        std::cerr << failures << " test check(s) failed\n";
        return 1;
    }
    std::cout << "all MPTCP tests passed\n";
    return 0;
}
