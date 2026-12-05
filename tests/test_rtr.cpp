#include "rpki_rtr/rtr.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

using namespace rpki_rtr;

namespace {

int g_failures = 0;

#define CHECK_TRUE(condition)                                                                     \
    do {                                                                                           \
        if (!(condition)) {                                                                       \
            std::cerr << "FAIL " << __FILE__ << ':' << __LINE__ << " CHECK_TRUE(" #condition ")\n"; \
            ++g_failures;                                                                          \
        }                                                                                          \
    } while (0)

#define CHECK_EQ(actual, expected)                                                                 \
    do {                                                                                           \
        auto&& check_actual = (actual);                                                           \
        auto&& check_expected = (expected);                                                       \
        if (!(check_actual == check_expected)) {                                                  \
            std::cerr << "FAIL " << __FILE__ << ':' << __LINE__ << " CHECK_EQ(" #actual           \
                      << ", " #expected << ")\n";                                                \
            ++g_failures;                                                                          \
        }                                                                                          \
    } while (0)

#define CHECK_ERROR_CODE(result, expected_code)                                                    \
    do {                                                                                           \
        const ParseResult& check_result = (result);                                               \
        CHECK_TRUE(!check_result.ok);                                                             \
        CHECK_TRUE(check_result.error.code == (expected_code));                                   \
        if (check_result.error.code != (expected_code)) {                                          \
            std::cerr << "  expected code " << static_cast<int>(expected_code)                   \
                      << " but got " << static_cast<int>(check_result.error.code) << " ("         \
                      << check_result.error.message << ")\n";                                       \
        }                                                                                          \
    } while (0)

Pdu base_pdu(PduType type, uint8_t version = 2, uint16_t session_id = 42) {
    Pdu pdu;
    pdu.protocol_version = version;
    pdu.type = type;
    pdu.session_id = session_id;
    return pdu;
}

Pdu cache_response(uint8_t version = 2, uint16_t session_id = 42) {
    return base_pdu(PduType::CacheResponse, version, session_id);
}

Pdu end_of_data(uint32_t serial = 1, uint8_t version = 2, uint16_t session_id = 42,
                uint32_t refresh = 3600, uint32_t retry = 600, uint32_t expire = 7200) {
    Pdu pdu = base_pdu(PduType::EndOfData, version, session_id);
    pdu.serial = serial;
    pdu.refresh_interval = refresh;
    pdu.retry_interval = retry;
    pdu.expire_interval = expire;
    return pdu;
}

std::array<uint8_t, 16> ipv4_address(std::array<uint8_t, 4> value) {
    std::array<uint8_t, 16> address{};
    for (size_t i = 0; i < value.size(); ++i) address[i] = value[i];
    return address;
}

Pdu ipv4_prefix(uint8_t version = 2, uint16_t session_id = 42, uint8_t flags = 1,
                 uint8_t prefix_length = 24, uint8_t max_length = 24, uint32_t asn = 100,
                 std::array<uint8_t, 4> address = {10, 0, 0, 0}) {
    Pdu pdu = base_pdu(PduType::Ipv4Prefix, version, session_id);
    pdu.flags = flags;
    pdu.prefix_length = prefix_length;
    pdu.max_length = max_length;
    pdu.asn = asn;
    pdu.address = ipv4_address(address);
    return pdu;
}

Pdu ipv6_prefix(uint8_t version = 2, uint16_t session_id = 42, uint8_t flags = 1,
                 uint8_t prefix_length = 64, uint8_t max_length = 128, uint32_t asn = 200,
                 std::array<uint8_t, 16> address = {0x20, 0x01, 0x0d, 0xb8, 0, 0, 0, 0,
                                                   0, 0, 0, 0, 0, 0, 0, 0}) {
    Pdu pdu = base_pdu(PduType::Ipv6Prefix, version, session_id);
    pdu.flags = flags;
    pdu.prefix_length = prefix_length;
    pdu.max_length = max_length;
    pdu.asn = asn;
    pdu.address = address;
    return pdu;
}

Pdu router_key(uint8_t version = 1, uint16_t session_id = 42, uint8_t flags = 1,
               uint32_t asn = 65000, const std::array<uint8_t, 20>& ski = {
                   0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09,
                   0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x10, 0x11, 0x12, 0x13},
               std::vector<uint8_t> spki = {0x30, 0x0a, 0x06, 0x08, 0x2a, 0x86, 0x48,
                                            0xce, 0x3d, 0x03, 0x01, 0x07}) {
    Pdu pdu = base_pdu(PduType::RouterKey, version, session_id);
    pdu.flags = flags;
    pdu.asn = asn;
    pdu.ski = ski;
    pdu.subject_public_key_info = std::move(spki);
    return pdu;
}

Pdu aspa_record(uint8_t version = 2, uint16_t session_id = 42, uint8_t flags = 1,
                 uint32_t customer_asn = 64500,
                 std::vector<uint32_t> providers = {64501, 64502}) {
    Pdu pdu = base_pdu(PduType::Aspa, version, session_id);
    pdu.flags = flags;
    pdu.customer_asn = customer_asn;
    pdu.provider_asns = std::move(providers);
    return pdu;
}

std::vector<uint8_t> wire(const Pdu& pdu) {
    return encode_pdu(pdu);
}

void put_u32(std::vector<uint8_t>& bytes, size_t offset, uint32_t value) {
    bytes[offset] = static_cast<uint8_t>((value >> 24) & 0xffU);
    bytes[offset + 1] = static_cast<uint8_t>((value >> 16) & 0xffU);
    bytes[offset + 2] = static_cast<uint8_t>((value >> 8) & 0xffU);
    bytes[offset + 3] = static_cast<uint8_t>(value & 0xffU);
}

std::vector<uint8_t> with_length(std::vector<uint8_t> bytes, uint32_t length) {
    put_u32(bytes, 4, length);
    return bytes;
}

std::vector<uint8_t> truncated_frame(const std::vector<uint8_t>& bytes, size_t size) {
    std::vector<uint8_t> result = bytes;
    result.resize(size);
    return with_length(std::move(result), static_cast<uint32_t>(size));
}

std::vector<uint8_t> extended_frame(const std::vector<uint8_t>& bytes, size_t size) {
    std::vector<uint8_t> result = bytes;
    result.resize(size, 0);
    return with_length(std::move(result), static_cast<uint32_t>(size));
}

HandleResult feed(SessionMachine& session, const Pdu& pdu) {
    return session.push_bytes(wire(pdu));
}

void establish_v2_session(SessionMachine& session, uint16_t session_id = 42) {
    session.begin_full_sync(ProtocolVersion::V2);
    HandleResult response = feed(session, cache_response(2, session_id));
    CHECK_TRUE(response.ok);
    CHECK_TRUE(session.version_negotiated());
    CHECK_EQ(session.session_id(), session_id);
}

void test_codec_roundtrip_and_framing() {
    std::vector<Pdu> pdus;

    Pdu notify = base_pdu(PduType::SerialNotify, 2, 7);
    notify.serial = 0x12345678U;
    pdus.push_back(notify);

    Pdu query = base_pdu(PduType::SerialQuery, 1, 9);
    query.serial = 42;
    pdus.push_back(query);

    pdus.push_back(base_pdu(PduType::ResetQuery, 2, 0));
    pdus.push_back(base_pdu(PduType::CacheResponse, 2, 42));
    pdus.push_back(ipv4_prefix());
    pdus.push_back(ipv6_prefix());

    Pdu eod_v0 = end_of_data(0xdeadbeefU, 0, 42);
    pdus.push_back(eod_v0);
    pdus.push_back(end_of_data(99, 2, 42, 100, 20, 600));
    pdus.push_back(base_pdu(PduType::CacheReset, 2, 42));
    pdus.push_back(router_key());
    pdus.push_back(aspa_record());

    Pdu error = base_pdu(PduType::ErrorReport, 2, 42);
    error.error_code = static_cast<uint16_t>(WireErrorCode::UnexpectedProtocolVersion);
    error.encapsulated_pdu = wire(base_pdu(PduType::ResetQuery, 2, 0));
    error.error_text = "unexpected version";
    pdus.push_back(error);

    std::vector<uint8_t> coalesced;
    for (const Pdu& pdu : pdus) {
        const std::vector<uint8_t> encoded = wire(pdu);
        ParseResult parsed = parse_pdu(encoded);
        CHECK_TRUE(parsed.ok);
        if (!parsed.ok) {
            std::cerr << "roundtrip failed for type " << static_cast<int>(pdu.type) << ": "
                      << parsed.error.message << '\n';
            continue;
        }
        CHECK_EQ(parsed.pdu.type, pdu.type);
        CHECK_EQ(parsed.pdu.protocol_version, pdu.protocol_version);
        CHECK_EQ(parsed.pdu.session_id, pdu.session_id);
        coalesced.insert(coalesced.end(), encoded.begin(), encoded.end());
    }

    for (size_t chunk_size : {size_t{1}, size_t{2}, size_t{3}, size_t{7}, size_t{64}}) {
        StreamDecoder decoder;
        std::vector<Pdu> decoded;
        for (size_t offset = 0; offset < coalesced.size(); offset += chunk_size) {
            const size_t count = std::min(chunk_size, coalesced.size() - offset);
            decoder.push(coalesced.data() + offset, count);
            while (true) {
                DecodeOutcome outcome = decoder.poll();
                if (outcome.status == DecodeOutcome::Status::NeedMore) break;
                if (outcome.status == DecodeOutcome::Status::Error) {
                    CHECK_TRUE(false);
                    std::cerr << "stream error chunk=" << chunk_size << ": "
                              << outcome.error.message << '\n';
                    break;
                }
                decoded.push_back(std::move(outcome.pdu));
            }
        }
        while (true) {
            DecodeOutcome outcome = decoder.poll();
            if (outcome.status == DecodeOutcome::Status::NeedMore) break;
            if (outcome.status == DecodeOutcome::Status::Error) {
                CHECK_TRUE(false);
                break;
            }
            decoded.push_back(std::move(outcome.pdu));
        }
        CHECK_EQ(decoded.size(), pdus.size());
        if (decoded.size() == pdus.size()) {
            for (size_t i = 0; i < pdus.size(); ++i) {
                CHECK_EQ(static_cast<int>(decoded[i].type), static_cast<int>(pdus[i].type));
                CHECK_EQ(decoded[i].protocol_version, pdus[i].protocol_version);
            }
            CHECK_EQ(decoded.back().error_text, std::string("unexpected version"));
            CHECK_EQ(decoded.back().encapsulated_pdu.size(), 8U);
            CHECK_EQ(decoded[static_cast<size_t>(10)].provider_asns,
                     (std::vector<uint32_t>{64501, 64502}));
            CHECK_EQ(decoded[static_cast<size_t>(9)].subject_public_key_info,
                     router_key().subject_public_key_info);
        }
    }
}

void test_exact_wire_layout() {
    const std::vector<uint8_t> expected_ipv4 = {
        0x01, 0x04, 0x00, 0x01, 0x00, 0x00, 0x00, 0x14, 0x01, 0x18, 0x18, 0x00,
        0x0a, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x64};
    CHECK_EQ(wire(ipv4_prefix(1, 1, 1, 24, 24, 100, {10, 0, 0, 0})), expected_ipv4);

    const std::vector<uint8_t> expected_aspa = {
        0x02, 0x0b, 0x00, 0x01, 0x00, 0x00, 0x00, 0x18, 0x01, 0x00, 0x00, 0x02,
        0x00, 0x00, 0xfb, 0xf4, 0x00, 0x00, 0xfb, 0xf5, 0x00, 0x00, 0xfb, 0xf6};
    CHECK_EQ(wire(aspa_record(2, 1, 1, 64500, {64501, 64502})), expected_aspa);

    const std::vector<uint8_t> expected_eod_v2 = {
        0x02, 0x07, 0x00, 0x2a, 0x00, 0x00, 0x00, 0x18, 0x00, 0x00, 0x00, 0x01,
        0x00, 0x00, 0x0e, 0x10, 0x00, 0x00, 0x02, 0x58, 0x00, 0x00, 0x1c, 0x20};
    CHECK_EQ(wire(end_of_data(1, 2, 42, 3600, 600, 7200)), expected_eod_v2);
}

void test_malformed_pdu_codes() {
    CHECK_ERROR_CODE(parse_pdu(std::vector<uint8_t>{1, 4, 0, 1}), DiagnosticCode::CorruptData);
    CHECK_ERROR_CODE(parse_pdu(std::vector<uint8_t>{1, 4, 0, 1, 0, 0, 0, 7}),
                     DiagnosticCode::CorruptData);
    CHECK_ERROR_CODE(parse_pdu(std::vector<uint8_t>{3, 2, 0, 0, 0, 0, 0, 8}),
                     DiagnosticCode::UnsupportedProtocolVersion);
    CHECK_ERROR_CODE(parse_pdu(std::vector<uint8_t>{2, 5, 0, 1, 0, 0, 0, 8}),
                     DiagnosticCode::UnsupportedPduType);

    std::vector<uint8_t> bad_flags = wire(ipv4_prefix());
    bad_flags[8] = 2;
    CHECK_ERROR_CODE(parse_pdu(bad_flags), DiagnosticCode::CorruptData);

    std::vector<uint8_t> bad_v4_length_order = wire(ipv4_prefix());
    bad_v4_length_order[9] = 25;
    bad_v4_length_order[10] = 24;
    CHECK_ERROR_CODE(parse_pdu(bad_v4_length_order), DiagnosticCode::CorruptData);

    std::vector<uint8_t> bad_v4_max = wire(ipv4_prefix());
    bad_v4_max[10] = 33;
    CHECK_ERROR_CODE(parse_pdu(bad_v4_max), DiagnosticCode::CorruptData);

    std::vector<uint8_t> bad_v4_host = wire(ipv4_prefix());
    bad_v4_host[15] = 1;
    CHECK_ERROR_CODE(parse_pdu(bad_v4_host), DiagnosticCode::CorruptData);

    std::vector<uint8_t> bad_v6_order = wire(ipv6_prefix());
    bad_v6_order[9] = 65;
    bad_v6_order[10] = 64;
    CHECK_ERROR_CODE(parse_pdu(bad_v6_order), DiagnosticCode::CorruptData);

    std::vector<uint8_t> bad_v6_max = wire(ipv6_prefix());
    bad_v6_max[10] = 129;
    CHECK_ERROR_CODE(parse_pdu(bad_v6_max), DiagnosticCode::CorruptData);

    std::vector<uint8_t> bad_v6_host = wire(ipv6_prefix());
    bad_v6_host[27] = 1;
    CHECK_ERROR_CODE(parse_pdu(bad_v6_host), DiagnosticCode::CorruptData);

    CHECK_ERROR_CODE(parse_pdu(truncated_frame(wire(ipv4_prefix()), 19)),
                     DiagnosticCode::CorruptData);
    CHECK_ERROR_CODE(parse_pdu(extended_frame(wire(ipv4_prefix()), 21)),
                     DiagnosticCode::CorruptData);
    CHECK_ERROR_CODE(parse_pdu(truncated_frame(wire(ipv6_prefix()), 31)),
                     DiagnosticCode::CorruptData);
    CHECK_ERROR_CODE(parse_pdu(extended_frame(wire(ipv6_prefix()), 33)),
                     DiagnosticCode::CorruptData);

    std::vector<uint8_t> bad_refresh = wire(end_of_data(1, 2, 42, 3600, 600, 7200));
    put_u32(bad_refresh, 12, 0);
    CHECK_ERROR_CODE(parse_pdu(bad_refresh), DiagnosticCode::CorruptData);

    std::vector<uint8_t> bad_retry = wire(end_of_data(1, 2, 42, 3600, 600, 7200));
    put_u32(bad_retry, 16, 7201);
    CHECK_ERROR_CODE(parse_pdu(bad_retry), DiagnosticCode::CorruptData);

    std::vector<uint8_t> bad_expire = wire(end_of_data(1, 2, 42, 3600, 600, 7200));
    put_u32(bad_expire, 20, 599);
    CHECK_ERROR_CODE(parse_pdu(bad_expire), DiagnosticCode::CorruptData);

    std::vector<uint8_t> v0_eod_as_v2_length = wire(end_of_data(1, 0, 42));
    v0_eod_as_v2_length[0] = 2;
    CHECK_ERROR_CODE(parse_pdu(v0_eod_as_v2_length), DiagnosticCode::CorruptData);

    std::vector<uint8_t> v2_eod_as_v0_length = wire(end_of_data(1, 2, 42));
    v2_eod_as_v0_length[0] = 0;
    CHECK_ERROR_CODE(parse_pdu(v2_eod_as_v0_length), DiagnosticCode::CorruptData);

    CHECK_ERROR_CODE(parse_pdu(truncated_frame(wire(router_key()), 33)),
                     DiagnosticCode::CorruptData);
    std::vector<uint8_t> bad_key_flags = wire(router_key());
    bad_key_flags[8] = 2;
    CHECK_ERROR_CODE(parse_pdu(bad_key_flags), DiagnosticCode::CorruptData);
    std::vector<uint8_t> bad_key_reserved = wire(router_key());
    bad_key_reserved[9] = 1;
    CHECK_ERROR_CODE(parse_pdu(bad_key_reserved), DiagnosticCode::CorruptData);
    std::vector<uint8_t> v0_router_key = wire(router_key(2));
    v0_router_key[0] = 0;
    CHECK_ERROR_CODE(parse_pdu(v0_router_key), DiagnosticCode::UnexpectedProtocolVersion);

    std::vector<uint8_t> unsorted_aspa = wire(aspa_record(2, 42, 1, 64500, {64501, 64502}));
    put_u32(unsorted_aspa, 16, 64502);
    put_u32(unsorted_aspa, 20, 64501);
    CHECK_ERROR_CODE(parse_pdu(unsorted_aspa), DiagnosticCode::CorruptData);

    std::vector<uint8_t> duplicate_aspa = wire(aspa_record(2, 42, 1, 64500, {64501, 64502}));
    put_u32(duplicate_aspa, 20, 64501);
    CHECK_ERROR_CODE(parse_pdu(duplicate_aspa), DiagnosticCode::CorruptData);

    std::vector<uint8_t> aspa_count_mismatch = wire(aspa_record());
    aspa_count_mismatch[11] = 3;
    CHECK_ERROR_CODE(parse_pdu(aspa_count_mismatch), DiagnosticCode::CorruptData);

    std::vector<uint8_t> bad_aspa_flags = wire(aspa_record());
    bad_aspa_flags[8] = 2;
    CHECK_ERROR_CODE(parse_pdu(bad_aspa_flags), DiagnosticCode::CorruptData);

    std::vector<uint8_t> bad_aspa_reserved = wire(aspa_record());
    bad_aspa_reserved[9] = 1;
    CHECK_ERROR_CODE(parse_pdu(bad_aspa_reserved), DiagnosticCode::CorruptData);

    std::vector<uint8_t> v1_aspa = wire(aspa_record(2));
    v1_aspa[0] = 1;
    CHECK_ERROR_CODE(parse_pdu(v1_aspa), DiagnosticCode::UnsupportedPduType);

    Pdu invalid_utf8_error = base_pdu(PduType::ErrorReport, 2, 42);
    invalid_utf8_error.error_code = 0;
    invalid_utf8_error.error_text = "abc";
    std::vector<uint8_t> invalid_utf8 = wire(invalid_utf8_error);
    invalid_utf8[16] = 0xff;
    CHECK_ERROR_CODE(parse_pdu(invalid_utf8), DiagnosticCode::CorruptData);

    std::vector<uint8_t> bad_text_length = wire(invalid_utf8_error);
    bad_text_length[15] = 4;
    CHECK_ERROR_CODE(parse_pdu(bad_text_length), DiagnosticCode::CorruptData);

    CHECK_ERROR_CODE(parse_pdu(truncated_frame(wire(invalid_utf8_error), 15)),
                     DiagnosticCode::CorruptData);

    SessionMachine request_client;
    Pdu inbound_request = base_pdu(PduType::SerialQuery, 2, 1);
    inbound_request.serial = 1;
    HandleResult request_result = request_client.handle_pdu(inbound_request);
    CHECK_TRUE(!request_result.ok);
    CHECK_TRUE(request_result.error.has_value());
    CHECK_TRUE(request_result.error->code == DiagnosticCode::InvalidRequest);
    CHECK_EQ(static_cast<int>(request_result.error->wire_code),
             static_cast<int>(WireErrorCode::InvalidRequest));
}

void test_rfc1982_wrap_and_rollback() {
    CHECK_TRUE(serial_is_ahead(0xffffffffU, 0x00000000U));
    CHECK_TRUE(serial_is_ahead(0xfffffffeU, 0x00000002U));
    CHECK_TRUE(serial_is_ahead(0x00000000U, 0x00000001U));
    CHECK_TRUE(serial_is_at_or_after(5, 5));
    CHECK_TRUE(!serial_is_ahead(0x00000000U, 0xffffffffU));
    CHECK_TRUE(!serial_is_ahead(0x00000002U, 0xfffffffdU));

    SessionMachine session;
    session.begin_full_sync(ProtocolVersion::V2);
    CHECK_TRUE(feed(session, cache_response(2, 42)).ok);
    HandleResult first_eod = feed(session, end_of_data(0xfffffffeU));
    CHECK_TRUE(first_eod.ok);
    CHECK_TRUE(first_eod.batch_committed);
    CHECK_EQ(session.serial(), 0xfffffffeU);

    CHECK_TRUE(session.begin_serial_query().size() == 12U);
    CHECK_TRUE(feed(session, cache_response(2, 42)).ok);
    CHECK_TRUE(feed(session, ipv4_prefix(2, 42, 1, 24, 24, 100, {10, 0, 0, 0})).ok);
    HandleResult wrapped_eod = feed(session, end_of_data(0x00000002U));
    CHECK_TRUE(wrapped_eod.ok);
    CHECK_TRUE(wrapped_eod.batch_committed);
    CHECK_EQ(session.serial(), 2U);
    CHECK_EQ(session.active_table().prefixes.size(), 1U);

    CHECK_TRUE(session.begin_serial_query().size() == 12U);
    CHECK_TRUE(feed(session, cache_response(2, 42)).ok);
    CHECK_TRUE(feed(session, ipv4_prefix(2, 42, 1, 24, 24, 101, {192, 168, 1, 0})).ok);
    HandleResult rollback = feed(session, end_of_data(0xfffffffdU));
    CHECK_TRUE(!rollback.ok);
    CHECK_TRUE(rollback.error.has_value());
    CHECK_TRUE(rollback.error->code == DiagnosticCode::SerialRollback);
    CHECK_EQ(session.serial(), 2U);
    CHECK_EQ(session.active_table().prefixes.size(), 1U);
    const PrefixRecord rolled_back_record{4, ipv4_address({192, 168, 1, 0}), 24, 24, 101};
    CHECK_TRUE(session.active_table().prefixes.find(rolled_back_record) ==
               session.active_table().prefixes.end());
}

void test_partial_batch_atomicity() {
    SessionMachine session;
    establish_v2_session(session);
    CHECK_TRUE(feed(session, ipv4_prefix(2, 42, 1, 24, 24, 100, {10, 0, 0, 0})).ok);
    CHECK_TRUE(feed(session, end_of_data(1)).batch_committed);
    CHECK_EQ(session.active_table().prefixes.size(), 1U);

    const std::vector<uint8_t> query = session.begin_serial_query();
    ParseResult query_parsed = parse_pdu(query);
    CHECK_TRUE(query_parsed.ok);
    CHECK_EQ(query_parsed.pdu.type, PduType::SerialQuery);
    CHECK_EQ(query_parsed.pdu.serial, 1U);
    CHECK_TRUE(feed(session, cache_response(2, 42)).ok);

    const std::vector<uint8_t> staged_frame =
        wire(ipv4_prefix(2, 42, 1, 24, 24, 101, {192, 168, 1, 0}));
    const size_t split = 10;
    HandleResult first_chunk = session.push_bytes(staged_frame.data(), split);
    CHECK_TRUE(first_chunk.ok);
    CHECK_EQ(session.active_table().prefixes.size(), 1U);
    CHECK_EQ(session.staged_operation_count(), 0U);

    HandleResult second_chunk = session.push_bytes(staged_frame.data() + split,
                                                    staged_frame.size() - split);
    CHECK_TRUE(second_chunk.ok);
    CHECK_EQ(second_chunk.staged_operations, 1U);
    CHECK_EQ(session.active_table().prefixes.size(), 1U);
    CHECK_EQ(session.staged_operation_count(), 1U);

    session.discard_batch();
    CHECK_EQ(session.active_table().prefixes.size(), 1U);
    CHECK_EQ(session.staged_operation_count(), 0U);

    session.begin_serial_query();
    CHECK_TRUE(feed(session, cache_response(2, 42)).ok);
    CHECK_TRUE(feed(session, ipv4_prefix(2, 42, 1, 24, 24, 102, {172, 16, 0, 0})).ok);
    std::vector<uint8_t> malformed_mid_batch =
        wire(ipv4_prefix(2, 42, 1, 24, 24, 103, {172, 17, 0, 0}));
    malformed_mid_batch[8] = 2;
    HandleResult malformed_result = session.push_bytes(malformed_mid_batch);
    CHECK_TRUE(!malformed_result.ok);
    CHECK_TRUE(malformed_result.error.has_value());
    CHECK_TRUE(malformed_result.error->code == DiagnosticCode::CorruptData);
    CHECK_EQ(session.active_table().prefixes.size(), 1U);
    CHECK_TRUE(session.state() == SessionState::Failed);
}

void test_session_id_mutation_forces_reset() {
    SessionMachine session;
    establish_v2_session(session, 42);
    CHECK_TRUE(feed(session, ipv4_prefix(2, 42, 1, 24, 24, 100, {10, 0, 0, 0})).ok);
    CHECK_TRUE(feed(session, end_of_data(1, 2, 42)).batch_committed);

    session.begin_serial_query();
    CHECK_TRUE(feed(session, cache_response(2, 42)).ok);
    CHECK_TRUE(feed(session, ipv4_prefix(2, 42, 1, 24, 24, 101, {192, 168, 1, 0})).ok);
    CHECK_EQ(session.staged_operation_count(), 1U);

    HandleResult mismatch = feed(session, cache_response(2, 999));
    CHECK_TRUE(mismatch.ok);
    CHECK_TRUE(mismatch.reset_requested);
    CHECK_EQ(session.active_table().prefixes.size(), 1U);
    CHECK_EQ(session.staged_operation_count(), 0U);
    CHECK_TRUE(session.state() == SessionState::AwaitingCacheResponse);

    const std::vector<uint8_t> reset_bytes = session.drain_outbound();
    ParseResult reset_parsed = parse_pdu(reset_bytes);
    CHECK_TRUE(reset_parsed.ok);
    CHECK_EQ(reset_parsed.pdu.type, PduType::ResetQuery);
    CHECK_EQ(reset_parsed.pdu.protocol_version, 2U);
    CHECK_EQ(reset_parsed.pdu.session_id, 0U);

    HandleResult new_response = feed(session, cache_response(2, 999));
    CHECK_TRUE(new_response.ok);
    CHECK_EQ(session.session_id(), 999U);
    CHECK_TRUE(session.state() == SessionState::ReceivingBatch);

    CHECK_TRUE(feed(session, ipv4_prefix(2, 999, 1, 24, 24, 200, {203, 0, 113, 0})).ok);
    HandleResult new_eod = feed(session, end_of_data(2, 2, 999));
    CHECK_TRUE(new_eod.batch_committed);
    CHECK_EQ(session.serial(), 2U);
    CHECK_EQ(session.active_table().prefixes.size(), 1U);
    CHECK_EQ(session.active_table().prefixes.begin()->asn, 200U);

    SessionMachine cache_reset_session;
    establish_v2_session(cache_reset_session, 7);
    HandleResult reset_pdu = feed(cache_reset_session, base_pdu(PduType::CacheReset, 2, 7));
    CHECK_TRUE(reset_pdu.reset_requested);
    ParseResult forced_reset = parse_pdu(cache_reset_session.drain_outbound());
    CHECK_TRUE(forced_reset.ok);
    CHECK_EQ(forced_reset.pdu.type, PduType::ResetQuery);
}

void test_version_downgrade_intercepted() {
    SessionMachine v2_session;
    establish_v2_session(v2_session, 42);
    CHECK_TRUE(feed(v2_session, ipv4_prefix(2, 42, 1, 24, 24, 100, {10, 0, 0, 0})).ok);
    CHECK_TRUE(feed(v2_session, end_of_data(1, 2, 42)).batch_committed);

    HandleResult v0_prefix = feed(v2_session, ipv4_prefix(0, 42, 1, 24, 24, 100, {10, 0, 0, 0}));
    CHECK_TRUE(!v0_prefix.ok);
    CHECK_TRUE(v0_prefix.error.has_value());
    CHECK_TRUE(v0_prefix.error->code == DiagnosticCode::UnexpectedProtocolVersion);
    CHECK_EQ(static_cast<int>(v0_prefix.error->wire_code),
             static_cast<int>(WireErrorCode::UnexpectedProtocolVersion));
    CHECK_EQ(v2_session.active_table().prefixes.size(), 1U);
    CHECK_TRUE(v2_session.state() == SessionState::Failed);

    SessionMachine v1_session;
    v1_session.begin_full_sync(ProtocolVersion::V1);
    CHECK_TRUE(feed(v1_session, cache_response(1, 7)).ok);
    CHECK_TRUE(feed(v1_session, end_of_data(1, 1, 7, 3600, 600, 7200)).batch_committed);
    HandleResult v0_eod = feed(v1_session, end_of_data(2, 0, 7));
    CHECK_TRUE(!v0_eod.ok);
    CHECK_TRUE(v0_eod.error->code == DiagnosticCode::UnexpectedProtocolVersion);

    SessionMachine key_session;
    establish_v2_session(key_session, 42);
    std::vector<uint8_t> downgraded_key = wire(router_key(2, 42));
    downgraded_key[0] = 0;
    HandleResult key_result = key_session.push_bytes(downgraded_key);
    CHECK_TRUE(!key_result.ok);
    CHECK_TRUE(key_result.error->code == DiagnosticCode::UnexpectedProtocolVersion);
}

void test_router_key_aspa_atomic_commit() {
    SessionMachine session;
    session.set_now(1000);
    establish_v2_session(session, 42);

    const std::array<uint8_t, 20> ski = {0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27,
                                         0x28, 0x29, 0x2a, 0x2b, 0x2c, 0x2d, 0x2e, 0x2f,
                                         0x30, 0x31, 0x32, 0x33};
    const std::vector<uint8_t> spki = {0x30, 0x10, 0x06, 0x07, 0x2a, 0x86, 0x48, 0xce,
                                       0x3d, 0x02, 0x01, 0x06, 0x05, 0x2b, 0x81, 0x04,
                                       0x00, 0x22};

    CHECK_TRUE(feed(session, ipv4_prefix(2, 42, 1, 24, 24, 64496, {192, 0, 2, 0})).ok);
    CHECK_TRUE(feed(session, router_key(2, 42, 1, 65000, ski, spki)).ok);
    CHECK_TRUE(feed(session, aspa_record(2, 42, 1, 64500, {64501, 64502})).ok);

    HandleResult commit = feed(session, end_of_data(1, 2, 42, 3600, 600, 7200));
    CHECK_TRUE(commit.ok);
    CHECK_TRUE(commit.batch_committed);
    CHECK_EQ(session.active_table().prefixes.size(), 1U);
    CHECK_EQ(session.active_table().router_keys.size(), 1U);
    CHECK_EQ(session.active_table().aspas.size(), 1U);

    const RouterKeyRecord& committed_key = *session.active_table().router_keys.begin();
    CHECK_EQ(committed_key.asn, 65000U);
    CHECK_EQ(committed_key.ski, ski);
    CHECK_EQ(committed_key.subject_public_key_info, spki);
    const AspaRecord& committed_aspa = *session.active_table().aspas.begin();
    CHECK_EQ(committed_aspa.customer_asn, 64500U);
    CHECK_EQ(committed_aspa.provider_asns, (std::vector<uint32_t>{64501, 64502}));

    session.begin_serial_query();
    CHECK_TRUE(feed(session, cache_response(2, 42)).ok);
    CHECK_TRUE(feed(session, ipv4_prefix(2, 42, 0, 24, 24, 64496, {192, 0, 2, 0})).ok);
    CHECK_TRUE(feed(session, router_key(2, 42, 0, 65000, ski, spki)).ok);
    CHECK_TRUE(feed(session, aspa_record(2, 42, 1, 64500, {64503})).ok);
    HandleResult update_commit = feed(session, end_of_data(2, 2, 42));
    CHECK_TRUE(update_commit.batch_committed);
    CHECK_EQ(session.active_table().prefixes.size(), 0U);
    CHECK_EQ(session.active_table().router_keys.size(), 0U);
    CHECK_EQ(session.active_table().aspas.size(), 1U);
    CHECK_EQ(session.active_table().aspas.begin()->provider_asns,
             std::vector<uint32_t>{64503});

    SessionMachine duplicate_session;
    establish_v2_session(duplicate_session);
    CHECK_TRUE(feed(duplicate_session, router_key(2, 42, 1, 65000, ski, spki)).ok);
    CHECK_TRUE(feed(duplicate_session, end_of_data(1)).batch_committed);
    duplicate_session.begin_serial_query();
    CHECK_TRUE(feed(duplicate_session, cache_response(2, 42)).ok);
    HandleResult duplicate =
        feed(duplicate_session, router_key(2, 42, 1, 65000, ski, spki));
    CHECK_TRUE(!duplicate.ok);
    CHECK_TRUE(duplicate.error->code == DiagnosticCode::DuplicateAnnouncement);
    CHECK_EQ(static_cast<int>(duplicate.error->wire_code),
             static_cast<int>(WireErrorCode::DuplicateAnnouncement));
    CHECK_EQ(duplicate_session.active_table().router_keys.size(), 1U);

    SessionMachine unknown_withdraw_session;
    establish_v2_session(unknown_withdraw_session);
    CHECK_TRUE(feed(unknown_withdraw_session, aspa_record(2, 42, 1, 64500, {64501})).ok);
    CHECK_TRUE(feed(unknown_withdraw_session, end_of_data(1)).batch_committed);
    unknown_withdraw_session.begin_serial_query();
    CHECK_TRUE(feed(unknown_withdraw_session, cache_response(2, 42)).ok);
    HandleResult unknown =
        feed(unknown_withdraw_session, aspa_record(2, 42, 0, 64999, {}));
    CHECK_TRUE(!unknown.ok);
    CHECK_TRUE(unknown.error->code == DiagnosticCode::WithdrawalUnknownRecord);
    CHECK_EQ(static_cast<int>(unknown.error->wire_code),
             static_cast<int>(WireErrorCode::WithdrawalOfUnknownRecord));
    CHECK_EQ(unknown_withdraw_session.active_table().aspas.size(), 1U);
}

void test_timer_expiry_and_error_report() {
    SessionMachine session;
    session.set_now(1000);
    establish_v2_session(session);
    HandleResult commit = feed(session, end_of_data(1, 2, 42, 60, 30, 600));
    CHECK_TRUE(commit.batch_committed);
    CHECK_EQ(session.expires_at(), 1600U);
    CHECK_TRUE(!session.stale());

    session.set_now(1599);
    CHECK_TRUE(!session.stale());
    session.set_now(1600);
    CHECK_TRUE(!session.stale());
    session.set_now(1601);
    CHECK_TRUE(session.stale());

    session.set_now(1700);
    session.begin_serial_query();
    CHECK_TRUE(feed(session, cache_response(2, 42)).ok);
    HandleResult refresh = feed(session, end_of_data(2, 2, 42, 60, 30, 600));
    CHECK_TRUE(refresh.batch_committed);
    CHECK_TRUE(!session.stale());
    CHECK_EQ(session.expires_at(), 2300U);

    SessionMachine error_session;
    establish_v2_session(error_session);
    Pdu report = base_pdu(PduType::ErrorReport, 2, 42);
    report.error_code = static_cast<uint16_t>(WireErrorCode::DuplicateAnnouncement);
    report.error_text = "duplicate";
    HandleResult report_result = feed(error_session, report);
    CHECK_TRUE(!report_result.ok);
    CHECK_TRUE(report_result.error->code == DiagnosticCode::DuplicateAnnouncement);
    CHECK_EQ(static_cast<int>(report_result.error->wire_code),
             static_cast<int>(WireErrorCode::DuplicateAnnouncement));

    std::vector<uint8_t> report_bytes = wire(report);
    CHECK_EQ(report_bytes.size(), 16U + report.error_text.size());
    CHECK_EQ(report_bytes[8], 0x00);
    CHECK_EQ(report_bytes[9], static_cast<uint8_t>(WireErrorCode::DuplicateAnnouncement));
}

} // namespace

int main() {
    struct TestCase {
        const char* name;
        void (*function)();
    };

    const TestCase tests[] = {
        {"codec roundtrip, coalescing and chunked framing", test_codec_roundtrip_and_framing},
        {"exact RFC wire layouts", test_exact_wire_layout},
        {"malformed PDU precision and error codes", test_malformed_pdu_codes},
        {"RFC 1982 wrap and rollback rejection", test_rfc1982_wrap_and_rollback},
        {"half batch interruption leaves active table unchanged", test_partial_batch_atomicity},
        {"Session ID mutation triggers reset query", test_session_id_mutation_forces_reset},
        {"protocol version downgrade interception", test_version_downgrade_intercepted},
        {"Router Key and ASPA atomic commit", test_router_key_aspa_atomic_commit},
        {"RFC timers, Stale marking and Error Report mapping", test_timer_expiry_and_error_report},
    };

    for (const TestCase& test : tests) {
        const int before = g_failures;
        std::cout << "[ RUN      ] " << test.name << '\n';
        test.function();
        if (g_failures == before) {
            std::cout << "[       OK ] " << test.name << '\n';
        } else {
            std::cout << "[  FAILED  ] " << test.name << " (" << g_failures - before
                      << " assertion failures)\n";
        }
    }

    if (g_failures == 0) {
        std::cout << "All " << sizeof(tests) / sizeof(tests[0])
                  << " test groups passed.\n";
        return 0;
    }
    std::cerr << g_failures << " assertion(s) failed.\n";
    return 1;
}
