#include "tls13_guard/tls13_guard.hpp"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

using namespace tls13_guard;

namespace {

int g_check_count = 0;
int g_check_failure_count = 0;

#define CHECK(condition)                                                                      \
    do {                                                                                     \
        ++g_check_count;                                                                     \
        if (!(condition)) {                                                                  \
            ++g_check_failure_count;                                                         \
            std::cerr << "CHECK failed: " #condition " at " << __FILE__ << ':' << __LINE__   \
                      << '\n';                                                               \
        }                                                                                    \
    } while (0)

#define CHECK_STATUS_OK(status_expression)                                                    \
    do {                                                                                     \
        const Status check_status_ = (status_expression);                                    \
        ++g_check_count;                                                                     \
        if (!check_status_.ok()) {                                                           \
            ++g_check_failure_count;                                                         \
            std::cerr << "Expected OK at " << __FILE__ << ':' << __LINE__ << " but got "      \
                      << static_cast<int>(check_status_.code) << ": "                         \
                      << check_status_.message << '\n';                                     \
        }                                                                                    \
    } while (0)

#define CHECK_ERROR_CODE(status_expression, expected_code)                                    \
    do {                                                                                     \
        const Status check_status_ = (status_expression);                                    \
        ++g_check_count;                                                                     \
        if (check_status_.code != (expected_code)) {                                         \
            ++g_check_failure_count;                                                         \
            std::cerr << "Expected error " << static_cast<int>(expected_code)                \
                      << " but got " << static_cast<int>(check_status_.code) << " at "       \
                      << __FILE__ << ':' << __LINE__ << ": " << check_status_.message        \
                      << '\n';                                                               \
        }                                                                                    \
    } while (0)

#define CHECK_EQ(actual, expected)                                                            \
    do {                                                                                     \
        auto check_actual_ = (actual);                                                       \
        auto check_expected_ = (expected);                                                   \
        ++g_check_count;                                                                     \
        if (!(check_actual_ == check_expected_)) {                                           \
            ++g_check_failure_count;                                                         \
            std::cerr << "CHECK_EQ failed at " << __FILE__ << ':' << __LINE__ << '\n';       \
        }                                                                                    \
    } while (0)

void append_u8(Bytes& output, Byte value) {
    output.push_back(value);
}

void append_u16(Bytes& output, std::uint16_t value) {
    output.push_back(static_cast<Byte>((value >> 8) & 0x00FFU));
    output.push_back(static_cast<Byte>(value & 0x00FFU));
}

void append_u24(Bytes& output, std::uint32_t value) {
    output.push_back(static_cast<Byte>((value >> 16) & 0xFFU));
    output.push_back(static_cast<Byte>((value >> 8) & 0xFFU));
    output.push_back(static_cast<Byte>(value & 0xFFU));
}

void append_u32(Bytes& output, std::uint32_t value) {
    output.push_back(static_cast<Byte>((value >> 24) & 0xFFU));
    output.push_back(static_cast<Byte>((value >> 16) & 0xFFU));
    output.push_back(static_cast<Byte>((value >> 8) & 0xFFU));
    output.push_back(static_cast<Byte>(value & 0xFFU));
}

void append_bytes(Bytes& output, const Bytes& input) {
    output.insert(output.end(), input.begin(), input.end());
}

Bytes random_bytes(std::size_t length, Byte seed) {
    Bytes result;
    result.reserve(length);
    for (std::size_t index = 0; index < length; ++index) {
        const unsigned int value =
            static_cast<unsigned int>(seed) + static_cast<unsigned int>(index) * 7U +
            static_cast<unsigned int>(index >> 1);
        result.push_back(static_cast<Byte>(value & 0xFFU));
    }
    return result;
}

Bytes make_record(ContentType content_type,
                  const Bytes& payload,
                  std::uint16_t legacy_version = 0x0303U) {
    Bytes record;
    record.reserve(5U + payload.size());
    append_u8(record, static_cast<Byte>(content_type));
    append_u16(record, legacy_version);
    append_u16(record, static_cast<std::uint16_t>(payload.size()));
    append_bytes(record, payload);
    return record;
}

Bytes make_handshake(HandshakeType type, const Bytes& body) {
    Bytes message;
    message.reserve(4U + body.size());
    append_u8(message, static_cast<Byte>(type));
    append_u24(message, static_cast<std::uint32_t>(body.size()));
    append_bytes(message, body);
    return message;
}

Bytes make_extension(std::uint16_t type, const Bytes& data) {
    Bytes extension;
    extension.reserve(4U + data.size());
    append_u16(extension, type);
    append_u16(extension, static_cast<std::uint16_t>(data.size()));
    append_bytes(extension, data);
    return extension;
}

Bytes supported_versions_client_extension() {
    return make_extension(43U, Bytes{0x04U, 0x03U, 0x03U, 0x03U, 0x04U});
}

Bytes supported_versions_server_extension() {
    return make_extension(43U, Bytes{0x03U, 0x04U});
}

Bytes psk_key_exchange_modes_extension() {
    return make_extension(45U, Bytes{0x01U, 0x01U});
}

Bytes early_data_extension() {
    return make_extension(42U, Bytes{});
}

Bytes pre_shared_key_extension(const Bytes& ticket_id,
                               std::uint32_t obfuscated_ticket_age,
                               const Bytes& binder) {
    Bytes identity;
    append_u16(identity, static_cast<std::uint16_t>(ticket_id.size()));
    append_bytes(identity, ticket_id);
    append_u32(identity, obfuscated_ticket_age);

    Bytes identities;
    append_u16(identities, static_cast<std::uint16_t>(identity.size()));
    append_bytes(identities, identity);

    Bytes binder_entry;
    append_u8(binder_entry, static_cast<Byte>(binder.size()));
    append_bytes(binder_entry, binder);

    Bytes binders;
    append_u16(binders, static_cast<std::uint16_t>(binder_entry.size()));
    append_bytes(binders, binder_entry);

    Bytes data;
    append_bytes(data, identities);
    append_bytes(data, binders);
    return make_extension(41U, data);
}

Bytes make_client_hello_body(const Bytes& extensions, Byte random_seed = 0x20U) {
    Bytes body;
    const Bytes random = random_bytes(32U, random_seed);
    append_u16(body, 0x0303U);
    append_bytes(body, random);
    append_u8(body, 0x00U);
    append_u16(body, 0x0002U);
    append_u16(body, 0x1301U);
    append_u8(body, 0x01U);
    append_u8(body, 0x01U);
    append_u16(body, static_cast<std::uint16_t>(extensions.size()));
    append_bytes(body, extensions);
    return body;
}

Bytes make_server_hello_body(const Bytes& extensions, Byte random_seed = 0x40U) {
    Bytes body;
    const Bytes random = random_bytes(32U, random_seed);
    append_u16(body, 0x0303U);
    append_bytes(body, random);
    append_u8(body, 0x00U);
    append_u16(body, 0x1301U);
    append_u8(body, 0x00U);
    append_u16(body, static_cast<std::uint16_t>(extensions.size()));
    append_bytes(body, extensions);
    return body;
}

Bytes make_client_hello_record(const Bytes& extensions) {
    const Bytes body = make_client_hello_body(extensions);
    const Bytes handshake = make_handshake(HandshakeType::ClientHello, body);
    return make_record(ContentType::Handshake, handshake, 0x0301U);
}

Bytes make_server_hello_record(const Bytes& extensions, Byte random_seed = 0x40U) {
    const Bytes body = make_server_hello_body(extensions, random_seed);
    const Bytes handshake = make_handshake(HandshakeType::ServerHello, body);
    return make_record(ContentType::Handshake, handshake, 0x0303U);
}

Bytes valid_client_hello_record() {
    Bytes extensions;
    append_bytes(extensions, supported_versions_client_extension());
    append_bytes(extensions, make_extension(10U, Bytes{0x00U, 0x02U, 0x00U, 0x1DU}));
    append_bytes(extensions, make_extension(13U, Bytes{0x00U, 0x02U, 0x04U, 0x03U}));
    return make_client_hello_record(extensions);
}

Bytes valid_server_hello_record() {
    return make_server_hello_record(supported_versions_server_extension());
}

Bytes change_cipher_spec_record() {
    return make_record(ContentType::ChangeCipherSpec, Bytes{0x01U}, 0x0303U);
}

Bytes server_protected_record() {
    return make_record(ContentType::ApplicationData, Bytes{0xDEU, 0xADU, 0xBEU, 0xEFU},
                        0x0303U);
}

Bytes client_protected_record() {
    return make_record(ContentType::ApplicationData, Bytes(32U, 0x55U), 0x0303U);
}

void feed_valid_hello_flight(Tls13Guard& guard) {
    CHECK_STATUS_OK(guard.feed_client_to_server(valid_client_hello_record(), 1000U));
    CHECK_STATUS_OK(guard.feed_server_to_client(valid_server_hello_record(), 1000U));
}

void test_record_framing() {
    const Bytes payload{0x01U, 0x02U, 0x03U};
    const Bytes record = make_record(ContentType::Handshake, payload, 0x0301U);
    const Bytes large_payload(16384U, 0xABU);
    const Bytes large_record = make_record(ContentType::ApplicationData, large_payload);

    Bytes combined;
    append_bytes(combined, record);
    append_bytes(combined, large_record);

    RecordFramer framer;
    std::vector<Record> records;
    CHECK_STATUS_OK(framer.feed(ByteSpan(combined), records));
    CHECK_EQ(records.size(), std::size_t{2});
    CHECK_EQ(records[0].header.content_type, static_cast<Byte>(ContentType::Handshake));
    CHECK_EQ(records[0].header.legacy_record_version,
             static_cast<std::uint16_t>(0x0301U));
    CHECK_EQ(records[0].header.length, static_cast<std::uint16_t>(3U));
    CHECK(records[0].payload == payload);
    CHECK_EQ(records[1].header.length, static_cast<std::uint16_t>(16384U));
    CHECK_EQ(records[1].payload.size(), std::size_t{16384U});

    RecordHeader header;
    CHECK_STATUS_OK(parse_record_header(ByteSpan(record), header));
    CHECK_EQ(header.length, static_cast<std::uint16_t>(3U));

    RecordFramer partial_framer;
    std::vector<Record> partial_records;
    const Bytes first_header_part(record.begin(), record.begin() + 3);
    CHECK_STATUS_OK(partial_framer.feed(ByteSpan(first_header_part), partial_records));
    CHECK(partial_records.empty());
    CHECK_EQ(partial_framer.pending_size(), std::size_t{3});

    const Bytes remainder(record.begin() + 3, record.end());
    CHECK_STATUS_OK(partial_framer.feed(ByteSpan(remainder), partial_records));
    CHECK_EQ(partial_records.size(), std::size_t{1});
    CHECK(partial_records[0].payload == payload);

    const Bytes oversized_header{0x16U, 0x03U, 0x01U, 0x40U, 0x01U};
    RecordFramer oversized_framer;
    std::vector<Record> oversized_records;
    CHECK_ERROR_CODE(
        oversized_framer.feed(ByteSpan(oversized_header), oversized_records),
        ErrorCode::RecordLengthTooLarge);
}

void test_handshake_reassembly() {
    const Bytes body_one(300U, 0x11U);
    const Bytes body_two(40U, 0x22U);
    const Bytes message_one = make_handshake(HandshakeType::ClientHello, body_one);
    const Bytes message_two = make_handshake(HandshakeType::Finished, body_two);

    Bytes stream;
    append_bytes(stream, message_one);
    append_bytes(stream, message_two);

    HandshakeReassembler whole_reassembler;
    std::vector<HandshakeMessage> whole_messages;
    CHECK_STATUS_OK(
        whole_reassembler.append(ByteSpan(stream), ProtectionPhase::Plaintext, whole_messages));
    CHECK_EQ(whole_messages.size(), std::size_t{2});
    CHECK_EQ(whole_messages[0].type, static_cast<Byte>(HandshakeType::ClientHello));
    CHECK_EQ(whole_messages[0].length, static_cast<std::uint32_t>(body_one.size()));
    CHECK(whole_messages[0].body == body_one);
    CHECK_EQ(whole_messages[1].type, static_cast<Byte>(HandshakeType::Finished));
    CHECK(whole_messages[1].body == body_two);

    HandshakeReassembler split_reassembler;
    std::vector<HandshakeMessage> produced;
    const std::size_t cuts[] = {1U, 2U, 3U, 5U, 8U, 13U, 21U, 34U};
    std::size_t position = 0;
    std::size_t cut_index = 0;
    while (position < stream.size()) {
        std::size_t chunk_size = cuts[cut_index % (sizeof(cuts) / sizeof(cuts[0]))];
        ++cut_index;
        chunk_size = std::min(chunk_size, stream.size() - position);
        ByteSpan chunk(stream.data() + position, chunk_size);
        std::vector<HandshakeMessage> batch;
        CHECK_STATUS_OK(
            split_reassembler.append(chunk, ProtectionPhase::Plaintext, batch));
        for (HandshakeMessage& message : batch) {
            produced.push_back(std::move(message));
        }
        position += chunk_size;
    }
    CHECK_EQ(produced.size(), std::size_t{2});
    CHECK(produced[0].body == body_one);
    CHECK(produced[1].body == body_two);

    HandshakeReassembler phase_reassembler;
    std::vector<HandshakeMessage> phase_messages;
    const Bytes partial_header{0x01U, 0x00U};
    CHECK_STATUS_OK(phase_reassembler.append(
        ByteSpan(partial_header), ProtectionPhase::Plaintext, phase_messages));
    CHECK_ERROR_CODE(phase_reassembler.append(ByteSpan(Bytes{0x01U}),
                                              ProtectionPhase::Protected,
                                              phase_messages),
                     ErrorCode::CrossPhaseHandshakeFragment);
}

void test_extension_parsing() {
    Bytes duplicate_extensions;
    append_bytes(duplicate_extensions, supported_versions_client_extension());
    append_bytes(duplicate_extensions, supported_versions_client_extension());

    std::vector<Extension> extensions;
    CHECK_ERROR_CODE(parse_extensions(ByteSpan(duplicate_extensions), extensions),
                     ErrorCode::DuplicateExtension);

    const Bytes out_of_bounds_extension{0x00U, 0x2BU, 0x00U, 0x05U, 0x01U, 0x02U};
    std::vector<Extension> bounded_extensions;
    CHECK_ERROR_CODE(
        parse_extensions(ByteSpan(out_of_bounds_extension), bounded_extensions),
        ErrorCode::ExtensionLengthOutOfBounds);

    RecordFramer framer;
    std::vector<Record> records;
    CHECK_STATUS_OK(framer.feed(valid_client_hello_record(), records));
    CHECK_EQ(records.size(), std::size_t{1});

    HandshakeHeader handshake_header;
    CHECK_STATUS_OK(parse_handshake_header(ByteSpan(records[0].payload), handshake_header));
    HandshakeMessage client_hello_message;
    client_hello_message.type = handshake_header.type;
    client_hello_message.length = handshake_header.length;
    client_hello_message.body.assign(records[0].payload.begin() + 4,
                                       records[0].payload.end());

    ClientHelloInfo client_hello;
    CHECK_STATUS_OK(parse_client_hello(client_hello_message, client_hello));
    CHECK(client_hello.supported_versions_present);
    CHECK(std::find(client_hello.supported_versions.begin(),
                    client_hello.supported_versions.end(),
                    static_cast<std::uint16_t>(0x0304U)) !=
          client_hello.supported_versions.end());

    RecordFramer server_framer;
    std::vector<Record> server_records;
    CHECK_STATUS_OK(server_framer.feed(valid_server_hello_record(), server_records));
    ServerHelloInfo server_hello;
    CHECK_STATUS_OK(parse_server_hello_body(
        ByteSpan(server_records[0].payload.data() + 4,
                 server_records[0].payload.size() - 4U),
        server_hello));
    CHECK(server_hello.supported_versions_present);
    CHECK_EQ(server_hello.selected_version, static_cast<std::uint16_t>(0x0304U));
    CHECK(!server_hello.downgrade_sentinel);
}

void test_compliant_tls13_handshake() {
    Tls13Guard guard;

    CHECK_STATUS_OK(guard.feed_client_to_server(valid_client_hello_record(), 1000U));
    CHECK(guard.report().client_hello_seen);
    CHECK_EQ(guard.report().stage, SessionStage::ClientHelloSeen);

    CHECK_STATUS_OK(guard.feed_server_to_client(valid_server_hello_record(), 1001U));
    CHECK(guard.report().server_hello_seen);
    CHECK_EQ(guard.report().stage, SessionStage::ServerHelloSeen);

    CHECK_STATUS_OK(guard.feed_server_to_client(change_cipher_spec_record(), 1002U));
    CHECK_EQ(guard.report().server_change_cipher_spec_count, 1U);

    CHECK_STATUS_OK(guard.feed_server_to_client(server_protected_record(), 1003U));
    CHECK(guard.report().server_protected_flight_seen);
    CHECK_EQ(guard.report().stage, SessionStage::ServerProtectedFlight);

    CHECK_STATUS_OK(guard.feed_client_to_server(change_cipher_spec_record(), 1004U));
    CHECK_EQ(guard.report().client_change_cipher_spec_count, 1U);

    CHECK_STATUS_OK(guard.feed_client_to_server(client_protected_record(), 1005U));
    CHECK(guard.report().client_protected_record_seen);
    CHECK_EQ(guard.report().stage, SessionStage::ClientProtectedFlight);

    CHECK_STATUS_OK(guard.mark_handshake_completed());
    CHECK(guard.report().handshake_completed);
    CHECK_EQ(guard.report().stage, SessionStage::Completed);
    CHECK_EQ(guard.report().records_processed, std::size_t{6});
}

void test_incremental_and_cross_record_handshake() {
    Tls13Guard byte_at_a_time_guard;
    const Bytes client_record = valid_client_hello_record();
    for (std::size_t index = 0; index < client_record.size(); ++index) {
        const ByteSpan chunk(client_record.data() + index, 1U);
        CHECK_STATUS_OK(byte_at_a_time_guard.feed_client_to_server(chunk, 1000U));
    }
    CHECK(byte_at_a_time_guard.report().client_hello_seen);
    CHECK_EQ(byte_at_a_time_guard.report().handshake_messages_processed, std::size_t{1});

    Bytes extensions;
    append_bytes(extensions, supported_versions_client_extension());
    const Bytes client_body = make_client_hello_body(extensions);
    const Bytes client_frame = make_handshake(HandshakeType::ClientHello, client_body);
    constexpr std::size_t kSplitOffset = 17U;
    const Bytes first_handshake_chunk(client_frame.begin(),
                                      client_frame.begin() + kSplitOffset);
    const Bytes second_handshake_chunk(client_frame.begin() + kSplitOffset,
                                       client_frame.end());
    const Bytes first_record =
        make_record(ContentType::Handshake, first_handshake_chunk, 0x0301U);
    const Bytes second_record =
        make_record(ContentType::Handshake, second_handshake_chunk, 0x0301U);

    Tls13Guard cross_record_guard;
    CHECK_STATUS_OK(cross_record_guard.feed_client_to_server(first_record, 2000U));
    CHECK(!cross_record_guard.report().client_hello_seen);
    CHECK_EQ(cross_record_guard.report().handshake_messages_processed, std::size_t{0});

    CHECK_STATUS_OK(cross_record_guard.feed_client_to_server(second_record, 2001U));
    CHECK(cross_record_guard.report().client_hello_seen);
    CHECK_EQ(cross_record_guard.report().handshake_messages_processed, std::size_t{1});
}

void test_downgrade_sentinel_blocked() {
    const Byte sentinel_markers[] = {0x00U, 0x01U};
    for (Byte marker : sentinel_markers) {
        Bytes random = random_bytes(32U, 0x50U);
        const Bytes prefix{0x44U, 0x4FU, 0x57U, 0x4EU, 0x47U, 0x52U, 0x44U};
        for (std::size_t index = 0; index < prefix.size(); ++index) {
            random[24U + index] = prefix[index];
        }
        random[31] = marker;

        CHECK(is_downgrade_sentinel(random));

        const Bytes server_body =
            make_server_hello_body(supported_versions_server_extension(), 0x60U);
        Bytes mutated_body = server_body;
        // The random is fixed at body offset 2 (legacy version is two bytes).
        for (std::size_t index = 0; index < random.size(); ++index) {
            mutated_body[2U + index] = random[index];
        }
        const Bytes server_handshake = make_handshake(HandshakeType::ServerHello, mutated_body);
        const Bytes server_record =
            make_record(ContentType::Handshake, server_handshake, 0x0303U);

        Tls13Guard guard;
        CHECK_STATUS_OK(guard.feed_client_to_server(valid_client_hello_record(), 0U));
        CHECK_ERROR_CODE(guard.feed_server_to_client(server_record, 0U),
                         ErrorCode::DowngradeSentinel);
        CHECK(guard.report().downgrade_sentinel_detected);
        CHECK(guard.report().failed);
    }

    Bytes plain_random = random_bytes(32U, 0x50U);
    CHECK(!is_downgrade_sentinel(plain_random));
}

void test_psk_extension_order_and_modes() {
    const Bytes ticket_id{0x74U, 0x69U, 0x63U, 0x6BU};
    const Bytes binder{0x01U, 0x02U, 0x03U, 0x04U};

    Bytes valid_extensions;
    append_bytes(valid_extensions, supported_versions_client_extension());
    append_bytes(valid_extensions, psk_key_exchange_modes_extension());
    append_bytes(valid_extensions, pre_shared_key_extension(ticket_id, 1234U, binder));
    const Bytes valid_record = make_client_hello_record(valid_extensions);

    Tls13Guard valid_guard;
    CHECK_STATUS_OK(valid_guard.feed_client_to_server(valid_record, 0U));

    Bytes wrong_order_extensions;
    append_bytes(wrong_order_extensions, supported_versions_client_extension());
    append_bytes(wrong_order_extensions, pre_shared_key_extension(ticket_id, 1234U, binder));
    append_bytes(wrong_order_extensions, psk_key_exchange_modes_extension());
    const Bytes wrong_order_record = make_client_hello_record(wrong_order_extensions);

    Tls13Guard wrong_order_guard;
    CHECK_ERROR_CODE(wrong_order_guard.feed_client_to_server(wrong_order_record, 0U),
                     ErrorCode::PskNotLastExtension);

    Bytes missing_modes_extensions;
    append_bytes(missing_modes_extensions, supported_versions_client_extension());
    append_bytes(missing_modes_extensions, pre_shared_key_extension(ticket_id, 1234U, binder));
    const Bytes missing_modes_record = make_client_hello_record(missing_modes_extensions);

    Tls13Guard missing_modes_guard;
    CHECK_ERROR_CODE(missing_modes_guard.feed_client_to_server(missing_modes_record, 0U),
                     ErrorCode::MissingPskKeyExchangeModes);
}

void test_duplicate_extensions_blocked() {
    Bytes extensions;
    append_bytes(extensions, supported_versions_client_extension());
    append_bytes(extensions, supported_versions_client_extension());
    const Bytes record = make_client_hello_record(extensions);

    Tls13Guard guard;
    CHECK_ERROR_CODE(guard.feed_client_to_server(record, 0U),
                     ErrorCode::DuplicateExtension);
}

void test_change_cipher_spec_flood_and_bad_payload() {
    Tls13Guard flood_guard;
    feed_valid_hello_flight(flood_guard);

    const Bytes ccs = change_cipher_spec_record();
    CHECK_STATUS_OK(flood_guard.feed_server_to_client(ccs, 2000U));

    Bytes two_ccs;
    append_bytes(two_ccs, ccs);
    append_bytes(two_ccs, ccs);
    CHECK_ERROR_CODE(flood_guard.feed_server_to_client(two_ccs, 2001U),
                     ErrorCode::ChangeCipherSpecFlood);
    CHECK_EQ(flood_guard.report().server_change_cipher_spec_count, 2U);

    Tls13Guard wrong_byte_guard;
    feed_valid_hello_flight(wrong_byte_guard);
    const Bytes wrong_byte_ccs =
        make_record(ContentType::ChangeCipherSpec, Bytes{0x02U}, 0x0303U);
    CHECK_ERROR_CODE(wrong_byte_guard.feed_server_to_client(wrong_byte_ccs, 0U),
                     ErrorCode::InvalidChangeCipherSpec);

    Tls13Guard wrong_length_guard;
    feed_valid_hello_flight(wrong_length_guard);
    const Bytes wrong_length_ccs =
        make_record(ContentType::ChangeCipherSpec, Bytes{0x01U, 0x01U}, 0x0303U);
    CHECK_ERROR_CODE(wrong_length_guard.feed_server_to_client(wrong_length_ccs, 0U),
                     ErrorCode::InvalidChangeCipherSpec);
}

Bytes make_early_data_client_hello_record(const Bytes& ticket_id,
                                          std::uint32_t obfuscated_age,
                                          const Bytes& binder) {
    Bytes extensions;
    append_bytes(extensions, supported_versions_client_extension());
    append_bytes(extensions, psk_key_exchange_modes_extension());
    append_bytes(extensions, early_data_extension());
    append_bytes(extensions, pre_shared_key_extension(ticket_id, obfuscated_age, binder));
    return make_client_hello_record(extensions);
}

void test_zero_rtt_age_replay_and_methods() {
    constexpr std::uint64_t kIssuedAtMs = 1'000'000'000ULL;
    constexpr std::uint64_t kNowMs = 1'000'005'000ULL;
    constexpr std::uint32_t kAgeAdd = 0x11223344U;

    TicketRegistry tickets;
    TicketInfo ticket;
    ticket.ticket_id = Bytes{'t', 'i', 'c', 'k', 'e', 't', '-', '1'};
    ticket.age_add = kAgeAdd;
    ticket.issued_at_ms = kIssuedAtMs;
    ticket.lifetime_ms = 3'600'000ULL;
    tickets.upsert(ticket);

    ReplayPolicy replay_policy;
    replay_policy.window_ms = 60'000U;
    ReplayWindow replay_window(replay_policy);

    GuardPolicy policy;
    policy.age.clock_skew_ms = 10'000U;
    policy.replay = replay_policy;

    const Bytes binder{0x01U, 0x02U, 0x03U, 0x04U, 0x05U, 0x06U, 0x07U, 0x08U};
    const std::uint32_t valid_obfuscated_age = kAgeAdd + 5'000U;
    const Bytes early_record =
        make_early_data_client_hello_record(ticket.ticket_id, valid_obfuscated_age, binder);

    Tls13Guard guard(policy, tickets, replay_window);
    CHECK_STATUS_OK(guard.feed_client_to_server(early_record, kNowMs));
    CHECK(guard.report().early_data_offered);
    CHECK(guard.report().early_data_gate_passed);

    CHECK_STATUS_OK(guard.check_early_data_request("GET"));
    CHECK_STATUS_OK(guard.check_early_data_request("HEAD"));
    CHECK_ERROR_CODE(guard.check_early_data_request("POST"),
                     ErrorCode::NonIdempotentEarlyData);
    CHECK_ERROR_CODE(guard.check_early_data_request("DELETE"),
                     ErrorCode::NonIdempotentEarlyData);
    CHECK_ERROR_CODE(guard.check_early_data_request("post"),
                     ErrorCode::NonIdempotentEarlyData);
    CHECK_STATUS_OK(guard.check_request("POST", false));

    Tls13Guard replay_guard(policy, tickets, replay_window);
    CHECK_ERROR_CODE(replay_guard.feed_client_to_server(early_record, kNowMs + 1'000U),
                     ErrorCode::ReplayDetected);

    ReplayWindow age_replay_window(ReplayPolicy{});
    Tls13Guard stale_age_guard(policy, tickets, age_replay_window);
    const Bytes stale_record = make_early_data_client_hello_record(
        ticket.ticket_id, kAgeAdd + 20'000U, binder);
    CHECK_ERROR_CODE(stale_age_guard.feed_client_to_server(stale_record, kIssuedAtMs),
                     ErrorCode::TicketAgeOutOfWindow);

    ReplayWindow boundary_replay_window(ReplayPolicy{});
    Tls13Guard boundary_guard(policy, tickets, boundary_replay_window);
    const Bytes boundary_record = make_early_data_client_hello_record(
        ticket.ticket_id, kAgeAdd + 10'000U, binder);
    CHECK_STATUS_OK(boundary_guard.feed_client_to_server(boundary_record, kIssuedAtMs));
    CHECK(boundary_guard.report().early_data_gate_passed);

    ReplayWindow sliding_window(ReplayPolicy{1'000U, 100U});
    const Bytes replay_ticket{0x01U};
    const Bytes replay_binder{0x02U};
    CHECK(!sliding_window.check_and_remember(replay_ticket, replay_binder, 0U));
    CHECK(sliding_window.check_and_remember(replay_ticket, replay_binder, 500U));
    CHECK(!sliding_window.check_and_remember(replay_ticket, replay_binder, 1'500U));
    CHECK_EQ(sliding_window.size(), std::size_t{1});

    EarlyDataPolicy method_policy;
    CHECK_STATUS_OK(evaluate_request_method("PUT", true, method_policy));
    CHECK_ERROR_CODE(evaluate_request_method("DELETE", true, method_policy),
                     ErrorCode::NonIdempotentEarlyData);
}

void test_illegal_handshake_order() {
    Tls13Guard server_first_guard;
    CHECK_ERROR_CODE(server_first_guard.feed_server_to_client(valid_server_hello_record(), 0U),
                     ErrorCode::IllegalHandshakeOrder);

    Tls13Guard protected_before_hello_guard;
    const Bytes protected_record = make_record(ContentType::ApplicationData, Bytes{0x01U});
    CHECK_ERROR_CODE(protected_before_hello_guard.feed_client_to_server(protected_record, 0U),
                     ErrorCode::IllegalHandshakeOrder);

    Tls13Guard early_without_extension_guard;
    CHECK_STATUS_OK(early_without_extension_guard.feed_client_to_server(
        valid_client_hello_record(), 0U));
    CHECK_ERROR_CODE(early_without_extension_guard.feed_client_to_server(
        make_record(ContentType::ApplicationData, Bytes{0x01U}), 0U),
                     ErrorCode::IllegalHandshakeOrder);

    Tls13Guard plaintext_certificate_guard;
    CHECK_STATUS_OK(plaintext_certificate_guard.feed_client_to_server(
        valid_client_hello_record(), 0U));
    CHECK_STATUS_OK(plaintext_certificate_guard.feed_server_to_client(
        valid_server_hello_record(), 0U));
    const Bytes certificate_body(10U, 0x01U);
    const Bytes certificate_message =
        make_handshake(HandshakeType::Certificate, certificate_body);
    const Bytes certificate_record =
        make_record(ContentType::Handshake, certificate_message, 0x0303U);
    CHECK_ERROR_CODE(plaintext_certificate_guard.feed_server_to_client(certificate_record, 0U),
                     ErrorCode::IllegalHandshakeOrder);

    Tls13Guard bad_legacy_version_guard;
    const Bytes bad_legacy_version_record =
        make_record(ContentType::Alert, Bytes{0x01U, 0x02U}, 0x0302U);
    CHECK_ERROR_CODE(
        bad_legacy_version_guard.feed_client_to_server(bad_legacy_version_record, 0U),
        ErrorCode::InvalidLegacyVersion);
}

}  // namespace

int main() {
    test_record_framing();
    test_handshake_reassembly();
    test_extension_parsing();
    test_incremental_and_cross_record_handshake();
    test_compliant_tls13_handshake();
    test_downgrade_sentinel_blocked();
    test_psk_extension_order_and_modes();
    test_duplicate_extensions_blocked();
    test_change_cipher_spec_flood_and_bad_payload();
    test_zero_rtt_age_replay_and_methods();
    test_illegal_handshake_order();

    std::cout << "Ran " << g_check_count << " checks; failures=" << g_check_failure_count
              << '\n';
    if (g_check_failure_count == 0) {
        std::cout << "All TLS 1.3 guard tests passed\n";
        return 0;
    }
    return 1;
}
