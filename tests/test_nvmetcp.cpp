#include "nvmetcp/nvmetcp.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const char* expression, const char* file, int line) {
    if (!condition) {
        ++failures;
        std::cerr << file << ":" << line << ": check failed: " << expression
                  << '\n';
    }
}

template <typename Left, typename Right>
void check_equal(const Left& left,
                 const Right& right,
                 const char* expression,
                 const char* file,
                 int line) {
    if (!(left == right)) {
        ++failures;
        std::cerr << file << ":" << line << ": check failed: " << expression
                  << '\n';
    }
}

#define CHECK(condition) check((condition), #condition, __FILE__, __LINE__)
#define CHECK_EQ(left, right)                                                \
    check_equal((left), (right), #left " == " #right, __FILE__, __LINE__)

using Bytes = std::vector<std::uint8_t>;

Bytes make_bytes(std::size_t size, std::uint8_t seed = 0) {
    Bytes bytes(size);
    for (std::size_t index = 0; index < size; ++index) {
        bytes[index] = static_cast<std::uint8_t>(
            (seed + static_cast<std::uint8_t>(index * 37U)) & 0xFFU);
    }
    return bytes;
}

template <std::size_t Size>
std::array<std::uint8_t, Size> make_array(std::uint8_t seed = 0) {
    std::array<std::uint8_t, Size> bytes{};
    for (std::size_t index = 0; index < Size; ++index) {
        bytes[index] = static_cast<std::uint8_t>(
            (seed + static_cast<std::uint8_t>(index * 37U)) & 0xFFU);
    }
    return bytes;
}

std::vector<nvmetcp::ParsedPdu>
collect_pdus(const std::vector<nvmetcp::ParseEvent>& events) {
    std::vector<nvmetcp::ParsedPdu> pdus;
    for (const nvmetcp::ParseEvent& event : events) {
        if (event.kind == nvmetcp::ParseEvent::Kind::Pdu) {
            pdus.push_back(event.pdu);
        }
    }
    return pdus;
}

const nvmetcp::ProtocolError*
first_error(const std::vector<nvmetcp::ParseEvent>& events) {
    for (const nvmetcp::ParseEvent& event : events) {
        if (event.kind == nvmetcp::ParseEvent::Kind::Error) {
            return &event.error;
        }
    }
    return nullptr;
}

std::uint32_t read_u32(const Bytes& bytes, std::size_t offset) {
    return static_cast<std::uint32_t>(bytes[offset]) |
           (static_cast<std::uint32_t>(bytes[offset + 1U]) << 8U) |
           (static_cast<std::uint32_t>(bytes[offset + 2U]) << 16U) |
           (static_cast<std::uint32_t>(bytes[offset + 3U]) << 24U);
}

void append(Bytes& destination, const Bytes& source) {
    destination.insert(destination.end(), source.begin(), source.end());
}

void test_crc32c() {
    const std::string check_value = "123456789";
    const Bytes check_bytes(check_value.begin(), check_value.end());
    CHECK_EQ(nvmetcp::crc32c(check_bytes), 0xE3069283U);
    CHECK_EQ(nvmetcp::crc32c(nullptr, 0), 0U);

    const Bytes first = make_bytes(31, 1);
    const Bytes second = make_bytes(97, 2);
    Bytes combined = first;
    append(combined, second);
    const std::uint32_t first_crc = nvmetcp::crc32c(first);
    CHECK_EQ(nvmetcp::crc32c(second, first_crc),
             nvmetcp::crc32c(combined));
}

void test_codec_round_trips() {
    nvmetcp::EncodingOptions options;
    options.header_digest = true;
    options.data_digest = true;
    options.pdu_data_alignment = 8;

    const nvmetcp::IcReq request{0, 0, nvmetcp::kDigestAll, 7};
    const Bytes request_bytes = nvmetcp::encode_ic_req(request);
    nvmetcp::StreamParser parser;
    std::vector<nvmetcp::ParseEvent> events = parser.feed(request_bytes);
    CHECK_EQ(events.size(), static_cast<std::size_t>(1));
    CHECK(events[0].kind == nvmetcp::ParseEvent::Kind::Pdu);
    const nvmetcp::IcReq decoded_request =
        nvmetcp::decode_ic_req(events[0].pdu);
    CHECK_EQ(decoded_request.max_r2t, 7U);
    CHECK_EQ(decoded_request.digest, nvmetcp::kDigestAll);

    const nvmetcp::IcResp response{0, 0, nvmetcp::kDigestAll, 65536};
    const Bytes response_bytes = nvmetcp::encode_ic_resp(response);
    parser.reset();
    events = parser.feed(response_bytes);
    CHECK_EQ(events.size(), static_cast<std::size_t>(1));
    const nvmetcp::IcResp decoded_response =
        nvmetcp::decode_ic_resp(events[0].pdu);
    CHECK_EQ(decoded_response.max_h2c_data, 65536U);

    nvmetcp::CapsuleCmd command;
    command.command = make_array<64>(3);
    command.in_capsule_data = make_bytes(37, 4);
    const Bytes command_bytes =
        nvmetcp::encode_capsule_cmd(command, options);
    CHECK_EQ(static_cast<std::uint8_t>(command_bytes[3]) % 8U, 0U);
    CHECK(command_bytes[3] >= 72U + 4U);
    nvmetcp::ParserConfig parser_config;
    parser_config.header_digest = true;
    parser_config.data_digest = true;
    parser_config.pdu_data_alignment = 8;
    nvmetcp::StreamParser digest_parser(parser_config);
    events = digest_parser.feed(command_bytes);
    CHECK_EQ(events.size(), static_cast<std::size_t>(1));
    CHECK(events[0].kind == nvmetcp::ParseEvent::Kind::Pdu);
    const nvmetcp::CapsuleCmd decoded_command =
        nvmetcp::decode_capsule_cmd(events[0].pdu);
    CHECK(decoded_command.in_capsule_data == command.in_capsule_data);
    CHECK(decoded_command.command == command.command);

    nvmetcp::CapsuleResp capsule_response;
    capsule_response.completion = make_array<16>(9);
    const Bytes response_capsule =
        nvmetcp::encode_capsule_resp(capsule_response, options);
    parser.reset();
    events = parser.feed(response_capsule);
    CHECK_EQ(events.size(), static_cast<std::size_t>(1));
    const nvmetcp::CapsuleResp decoded_capsule_response =
        nvmetcp::decode_capsule_resp(events[0].pdu);
    CHECK(decoded_capsule_response.completion ==
          capsule_response.completion);

    nvmetcp::H2cData h2c;
    h2c.cccid = 0x1234;
    h2c.ttag = 0x5678;
    h2c.data_offset = 4096;
    h2c.data_seq = 17;
    h2c.last_pdu = true;
    h2c.data = make_bytes(129, 5);
    const Bytes h2c_bytes = nvmetcp::encode_h2c_data(h2c, options);
    parser.reset();
    events = parser.feed(h2c_bytes);
    CHECK_EQ(events.size(), static_cast<std::size_t>(1));
    const nvmetcp::H2cData decoded_h2c =
        nvmetcp::decode_h2c_data(events[0].pdu);
    CHECK_EQ(decoded_h2c.cccid, 0x1234U);
    CHECK_EQ(decoded_h2c.ttag, 0x5678U);
    CHECK_EQ(decoded_h2c.data_offset, 4096U);
    CHECK_EQ(decoded_h2c.data_seq, 17U);
    CHECK(decoded_h2c.last_pdu);
    CHECK(decoded_h2c.data == h2c.data);

    nvmetcp::C2hData c2h;
    c2h.cccid = 0x2345;
    c2h.ttag = 0x6789;
    c2h.data_offset = 8192;
    c2h.data_seq = 23;
    c2h.last_pdu = true;
    c2h.success = true;
    c2h.data = make_bytes(45, 6);
    const Bytes c2h_bytes = nvmetcp::encode_c2h_data(c2h, options);
    parser.reset();
    events = parser.feed(c2h_bytes);
    CHECK_EQ(events.size(), static_cast<std::size_t>(1));
    const nvmetcp::C2hData decoded_c2h =
        nvmetcp::decode_c2h_data(events[0].pdu);
    CHECK_EQ(decoded_c2h.cccid, 0x2345U);
    CHECK_EQ(decoded_c2h.ttag, 0x6789U);
    CHECK_EQ(decoded_c2h.data_offset, 8192U);
    CHECK_EQ(decoded_c2h.data_seq, 23U);
    CHECK(decoded_c2h.last_pdu);
    CHECK(decoded_c2h.success);

    const nvmetcp::R2t r2t{11, 22, 33, 44};
    const Bytes r2t_bytes = nvmetcp::encode_r2t(r2t, options);
    parser.reset();
    events = parser.feed(r2t_bytes);
    CHECK_EQ(events.size(), static_cast<std::size_t>(1));
    const nvmetcp::R2t decoded_r2t = nvmetcp::decode_r2t(events[0].pdu);
    CHECK_EQ(decoded_r2t.cccid, 11U);
    CHECK_EQ(decoded_r2t.ttag, 22U);
    CHECK_EQ(decoded_r2t.r2t_offset, 33U);
    CHECK_EQ(decoded_r2t.r2t_length, 44U);

    nvmetcp::TermReq h2c_term;
    h2c_term.type = nvmetcp::PduType::H2cTermReq;
    h2c_term.fatal_error_status =
        nvmetcp::FatalErrorStatus::HeaderDigestError;
    h2c_term.fatal_error_information = 72;
    h2c_term.message = "bad hdgst";
    const Bytes h2c_term_bytes =
        nvmetcp::encode_term_req(h2c_term, options);
    parser.reset();
    events = parser.feed(h2c_term_bytes);
    CHECK_EQ(events.size(), static_cast<std::size_t>(1));
    const nvmetcp::TermReq decoded_h2c_term =
        nvmetcp::decode_term_req(events[0].pdu);
    CHECK_EQ(static_cast<std::uint16_t>(decoded_h2c_term.fatal_error_status),
             static_cast<std::uint16_t>(
                 nvmetcp::FatalErrorStatus::HeaderDigestError));
    CHECK_EQ(decoded_h2c_term.fatal_error_information, 72U);
    CHECK_EQ(decoded_h2c_term.message, std::string("bad hdgst"));

    nvmetcp::TermReq c2h_term = h2c_term;
    c2h_term.type = nvmetcp::PduType::C2hTermReq;
    c2h_term.terminated_header = {0x07, 0x0C, 0x18, 0x1C, 1, 2, 3, 4};
    const Bytes c2h_term_bytes =
        nvmetcp::encode_term_req(c2h_term, options);
    parser.reset();
    events = parser.feed(c2h_term_bytes);
    CHECK_EQ(events.size(), static_cast<std::size_t>(1));
    const nvmetcp::TermReq decoded_c2h_term =
        nvmetcp::decode_term_req(events[0].pdu);
    CHECK(decoded_c2h_term.terminated_header ==
          c2h_term.terminated_header);
}

void test_byte_by_byte_stream_and_coalescing() {
    nvmetcp::EncodingOptions options;
    options.header_digest = true;
    options.data_digest = true;

    nvmetcp::CapsuleCmd command;
    command.command = make_array<64>(11);
    command.in_capsule_data = make_bytes(19, 12);

    nvmetcp::R2t r2t{9, 10, 0, 4096};
    nvmetcp::C2hData c2h;
    c2h.cccid = 9;
    c2h.ttag = 10;
    c2h.data_offset = 0;
    c2h.data_seq = 0;
    c2h.last_pdu = true;
    c2h.success = true;
    c2h.data = make_bytes(257, 13);

    Bytes stream;
    const Bytes first_pdu =
        nvmetcp::encode_capsule_cmd(command, options);
    append(stream, first_pdu);
    append(stream, nvmetcp::encode_r2t(r2t, options));
    append(stream, nvmetcp::encode_c2h_data(c2h, options));

    nvmetcp::ParserConfig config;
    config.header_digest = true;
    config.data_digest = true;
    nvmetcp::StreamParser parser(config);

    std::vector<nvmetcp::ParsedPdu> pdus;
    for (std::uint8_t byte : stream) {
        const std::vector<nvmetcp::ParseEvent> events =
            parser.feed(&byte, 1);
        const std::vector<nvmetcp::ParsedPdu> partial =
            collect_pdus(events);
        pdus.insert(pdus.end(), partial.begin(), partial.end());
    }
    CHECK(!parser.failed());
    CHECK_EQ(pdus.size(), static_cast<std::size_t>(3));
    CHECK(pdus[0].common.type == nvmetcp::PduType::CapsuleCmd);
    CHECK(pdus[1].common.type == nvmetcp::PduType::R2t);
    CHECK(pdus[2].common.type == nvmetcp::PduType::C2hData);

    nvmetcp::StreamParser half_parser(config);
    const std::size_t first_half = first_pdu.size() / 2U;
    std::vector<nvmetcp::ParseEvent> events =
        half_parser.feed(stream.data(), first_half);
    CHECK(events.empty());
    CHECK_EQ(half_parser.buffered_bytes(), first_half);
    events = half_parser.feed(stream.data() + first_half,
                              stream.size() - first_half);
    CHECK_EQ(collect_pdus(events).size(), static_cast<std::size_t>(3));
    CHECK_EQ(half_parser.buffered_bytes(), static_cast<std::size_t>(0));
}

void test_header_and_data_digest_tamper() {
    nvmetcp::EncodingOptions options;
    options.header_digest = true;
    options.data_digest = true;

    nvmetcp::ParserConfig config;
    config.header_digest = true;
    config.data_digest = true;

    nvmetcp::R2t r2t{5, 6, 0, 4096};
    Bytes header_tampered = nvmetcp::encode_r2t(r2t, options);
    header_tampered[10] ^= 0x80U;
    nvmetcp::StreamParser header_parser(config);
    const std::vector<nvmetcp::ParseEvent> header_events =
        header_parser.feed(header_tampered);
    const nvmetcp::ProtocolError* header_error =
        first_error(header_events);
    CHECK(header_error != nullptr);
    if (header_error != nullptr) {
        CHECK(header_error->status ==
              nvmetcp::FatalErrorStatus::HeaderDigestError);
        CHECK(!header_error->term_request.empty());
        nvmetcp::StreamParser term_parser(config);
        const std::vector<nvmetcp::ParseEvent> term_events =
            term_parser.feed(header_error->term_request);
        CHECK_EQ(term_events.size(), static_cast<std::size_t>(1));
        if (!term_events.empty()) {
            CHECK(term_events[0].kind ==
                  nvmetcp::ParseEvent::Kind::Pdu);
            const nvmetcp::TermReq term =
                nvmetcp::decode_term_req(term_events[0].pdu);
            CHECK(term.fatal_error_status ==
                  nvmetcp::FatalErrorStatus::HeaderDigestError);
        }
    }
    CHECK(header_parser.failed());

    nvmetcp::H2cData h2c;
    h2c.cccid = 3;
    h2c.ttag = 4;
    h2c.data_seq = 0;
    h2c.data = make_bytes(512, 7);
    Bytes data_tampered = nvmetcp::encode_h2c_data(h2c, options);
    const std::size_t data_offset = data_tampered[3];
    CHECK(data_offset >= 24U + 4U);
    data_tampered[data_offset + 5U] ^= 0x01U;
    nvmetcp::StreamParser data_parser(config);
    const std::vector<nvmetcp::ParseEvent> data_events =
        data_parser.feed(data_tampered);
    const nvmetcp::ProtocolError* data_error =
        first_error(data_events);
    CHECK(data_error != nullptr);
    if (data_error != nullptr) {
        CHECK(data_error->status ==
              nvmetcp::FatalErrorStatus::InvalidDataDigest);
        CHECK(!data_error->term_request.empty());
    }
}

void test_invalid_layouts_terminate_immediately() {
    nvmetcp::R2t r2t{1, 2, 0, 4096};
    Bytes invalid_pdo = nvmetcp::encode_r2t(r2t);
    invalid_pdo[3] = 2;
    nvmetcp::StreamParser pdo_parser;
    std::vector<nvmetcp::ParseEvent> events = pdo_parser.feed(invalid_pdo);
    const nvmetcp::ProtocolError* error = first_error(events);
    CHECK(error != nullptr);
    if (error != nullptr) {
        CHECK(error->status ==
              nvmetcp::FatalErrorStatus::DataOutOfRange);
        CHECK(!error->term_request.empty());
    }

    Bytes invalid_length = nvmetcp::encode_r2t(r2t);
    invalid_length[2] = 255;
    nvmetcp::StreamParser length_parser;
    events = length_parser.feed(invalid_length);
    error = first_error(events);
    CHECK(error != nullptr);
    if (error != nullptr) {
        CHECK(error->status ==
              nvmetcp::FatalErrorStatus::InvalidPduHeader);
    }

    Bytes invalid_type = nvmetcp::encode_r2t(r2t);
    invalid_type[0] = 0x42;
    nvmetcp::StreamParser type_parser;
    events = type_parser.feed(invalid_type);
    error = first_error(events);
    CHECK(error != nullptr);
    if (error != nullptr) {
        CHECK(error->status ==
              nvmetcp::FatalErrorStatus::InvalidPduHeader);
    }

    nvmetcp::H2cData h2c;
    h2c.cccid = 1;
    h2c.ttag = 2;
    h2c.data = make_bytes(64, 14);
    Bytes bad_data_length = nvmetcp::encode_h2c_data(h2c);
    bad_data_length[16] ^= 0x01U;
    nvmetcp::StreamParser data_length_parser;
    events = data_length_parser.feed(bad_data_length);
    error = first_error(events);
    CHECK(error != nullptr);
    if (error != nullptr) {
        CHECK(error->status ==
              nvmetcp::FatalErrorStatus::InvalidPduHeader);
    }
}

void test_connection_negotiation() {
    const nvmetcp::IcReq request{0, 0, nvmetcp::kDigestAll, 3};
    nvmetcp::ControllerNegotiationConfig config;
    config.max_h2c_data = 65536;
    config.enforce_minimum_max_h2c_data = true;
    nvmetcp::IcResp response;
    nvmetcp::NegotiatedParameters negotiated;
    nvmetcp::ProtocolError error;
    CHECK(nvmetcp::negotiate(request, config, response, &error,
                             &negotiated));
    CHECK_EQ(response.digest, nvmetcp::kDigestAll);
    CHECK_EQ(response.max_h2c_data, 65536U);
    CHECK(negotiated.header_digest);
    CHECK(negotiated.data_digest);
    CHECK_EQ(negotiated.max_r2t, 3U);

    config.support_data_digest = false;
    config.require_requested_digests = true;
    CHECK(!nvmetcp::negotiate(request, config, response, &error));
    CHECK(error.status ==
          nvmetcp::FatalErrorStatus::UnsupportedParameter);

    config.support_data_digest = true;
    config.require_requested_digests = false;
    config.max_h2c_data = 1024;
    config.enforce_minimum_max_h2c_data = true;
    CHECK(!nvmetcp::negotiate(request, config, response, &error));
    config.enforce_minimum_max_h2c_data = false;
    CHECK(nvmetcp::negotiate(request, config, response, &error));
    CHECK_EQ(response.max_h2c_data, 1024U);

    nvmetcp::NegotiatedParameters host_parameters;
    CHECK(nvmetcp::validate_ic_resp(request, response, host_parameters,
                                    error, false));
    CHECK_EQ(host_parameters.max_h2c_data, 1024U);

    nvmetcp::IcResp invalid_response = response;
    invalid_response.digest = nvmetcp::kDigestData;
    const nvmetcp::IcReq no_digest_request{0, 0, 0, 1};
    CHECK(!nvmetcp::validate_ic_resp(no_digest_request, invalid_response,
                                     host_parameters, error, false));
}

void test_r2t_write_flow_and_limits() {
    constexpr std::uint16_t kCccid = 0xCAFE;
    constexpr std::uint32_t kTotal = 10000;
    const Bytes payload = make_bytes(kTotal, 21);

    nvmetcp::WriteCommandConfig controller_config;
    controller_config.cccid = kCccid;
    controller_config.total_length = kTotal;
    controller_config.max_h2c_data = 4096;
    controller_config.max_r2t = 1;
    nvmetcp::R2TController controller(controller_config);
    nvmetcp::HostWriteTransfer host(kCccid, kTotal, 4096, 1);

    std::vector<std::uint8_t> received(kTotal, 0);

    nvmetcp::R2t first{};
    nvmetcp::R2t second{};
    CHECK(!controller.issue_r2t(first, 4096));
    CHECK(!controller.issue_r2t(second, 4096));
    CHECK(!host.accept_r2t(first));
    CHECK(!host.accept_r2t(second));
    CHECK_EQ(host.outstanding_r2t_count(), 2U);

    std::vector<nvmetcp::H2cData> pdus =
        host.build_h2c_data(payload);
    CHECK_EQ(pdus.size(), static_cast<std::size_t>(2));
    CHECK_EQ(pdus[0].data_seq, 0U);
    CHECK_EQ(pdus[1].data_seq, 1U);
    CHECK(!pdus[0].last_pdu);
    CHECK(!pdus[1].last_pdu);
    for (const nvmetcp::H2cData& pdu : pdus) {
        CHECK(!controller.receive_h2c_data(pdu));
        std::copy(pdu.data.begin(), pdu.data.end(),
                  received.begin() +
                      static_cast<std::ptrdiff_t>(pdu.data_offset));
    }
    CHECK_EQ(controller.outstanding_r2t_count(), 0U);

    nvmetcp::R2t third{};
    CHECK(!controller.issue_r2t(third));
    CHECK(!host.accept_r2t(third));
    pdus = host.build_h2c_data(payload);
    CHECK_EQ(pdus.size(), static_cast<std::size_t>(1));
    CHECK(pdus[0].last_pdu);
    CHECK_EQ(pdus[0].data_seq, 2U);
    CHECK_EQ(pdus[0].data_offset, 8192U);
    CHECK(!controller.receive_h2c_data(pdus[0]));
    std::copy(pdus[0].data.begin(), pdus[0].data.end(),
              received.begin() +
                  static_cast<std::ptrdiff_t>(pdus[0].data_offset));

    CHECK(controller.complete());
    CHECK(host.complete());
    CHECK(received == payload);
    CHECK_EQ(controller.bytes_received(), kTotal);
    CHECK_EQ(host.bytes_sent(), kTotal);

    nvmetcp::R2TController too_many(controller_config);
    controller_config.max_r2t = 0;
    too_many.reset(controller_config);
    CHECK(!too_many.issue_r2t(first, 100));
    CHECK(too_many.issue_r2t(second, 100).failed);
    CHECK_EQ(too_many.outstanding_r2t_count(), 1U);

    nvmetcp::HostWriteTransfer overlap_host(kCccid, kTotal, 4096, 4);
    CHECK(!overlap_host.accept_r2t(nvmetcp::R2t{kCccid, 1, 0, 4096}));
    const nvmetcp::FlowError overlap_error = overlap_host.accept_r2t(
        nvmetcp::R2t{kCccid, 2, 2048, 4096});
    CHECK(overlap_error.failed);
    CHECK(overlap_error.status ==
          nvmetcp::FatalErrorStatus::DataOutOfRange);

    const nvmetcp::FlowError out_of_range = overlap_host.accept_r2t(
        nvmetcp::R2t{kCccid, 3, 9000, 2000});
    CHECK(out_of_range.failed);
    CHECK(out_of_range.status ==
          nvmetcp::FatalErrorStatus::DataOutOfRange);

    nvmetcp::HostWriteTransfer limit_host(kCccid, kTotal, 4096, 0);
    CHECK(!limit_host.accept_r2t(nvmetcp::R2t{kCccid, 4, 0, 100}));
    const nvmetcp::FlowError limit_error =
        limit_host.accept_r2t(nvmetcp::R2t{kCccid, 5, 100, 100});
    CHECK(limit_error.failed);
    CHECK(limit_error.status ==
          nvmetcp::FatalErrorStatus::R2tLimitExceeded);

    nvmetcp::WriteCommandConfig io_config = controller_config;
    io_config.in_capsule_length = 5000;
    io_config.io_capsule_size = 4096;
    nvmetcp::R2TController io_controller;
    const nvmetcp::FlowError io_error = io_controller.reset(io_config);
    CHECK(io_error.failed);
    CHECK(io_error.status ==
          nvmetcp::FatalErrorStatus::DataLimitExceeded);

    nvmetcp::WriteCommandConfig capsule_config = controller_config;
    capsule_config.total_length = 8192;
    capsule_config.in_capsule_length = 4096;
    capsule_config.io_capsule_size = 4096;
    nvmetcp::R2TController capsule_controller(capsule_config);
    nvmetcp::R2t capsule_r2t{};
    CHECK(!capsule_controller.issue_r2t(capsule_r2t));
    CHECK_EQ(capsule_r2t.r2t_offset, 4096U);
    nvmetcp::HostWriteTransfer capsule_host(kCccid, 8192, 4096, 1, 4096);
    CHECK(!capsule_host.accept_r2t(capsule_r2t));
    const std::vector<nvmetcp::H2cData> capsule_pdus =
        capsule_host.build_h2c_data(make_bytes(8192, 22));
    CHECK_EQ(capsule_pdus.size(), static_cast<std::size_t>(1));
    if (!capsule_pdus.empty()) {
        CHECK_EQ(capsule_pdus[0].data_offset, 4096U);
        CHECK(capsule_pdus[0].last_pdu);
        CHECK(!capsule_controller.receive_h2c_data(capsule_pdus[0]));
        CHECK(capsule_controller.complete());
        CHECK(capsule_host.complete());
    }
}

void test_r2t_sequence_and_h2c_validation() {
    constexpr std::uint16_t kCccid = 7;
    constexpr std::uint32_t kTotal = 8192;
    const Bytes payload = make_bytes(kTotal, 31);

    nvmetcp::WriteCommandConfig config;
    config.cccid = kCccid;
    config.total_length = kTotal;
    config.max_h2c_data = 4096;
    config.max_r2t = 1;
    nvmetcp::R2TController controller(config);
    nvmetcp::R2t r2t{};
    CHECK(!controller.issue_r2t(r2t, kTotal));

    nvmetcp::H2cData pdu;
    pdu.cccid = kCccid;
    pdu.ttag = static_cast<std::uint16_t>(r2t.ttag + 1U);
    pdu.data_offset = 0;
    pdu.data_seq = 0;
    pdu.data = make_bytes(4096, 32);
    nvmetcp::FlowError error = controller.receive_h2c_data(pdu);
    CHECK(error.failed);
    CHECK(error.status == nvmetcp::FatalErrorStatus::PduSequenceError);

    pdu.ttag = r2t.ttag;
    pdu.data_seq = 5;
    error = controller.receive_h2c_data(pdu);
    CHECK(error.failed);
    CHECK(error.status == nvmetcp::FatalErrorStatus::PduSequenceError);

    pdu.data_seq = 0;
    pdu.data = make_bytes(4096, 33);
    CHECK(!controller.receive_h2c_data(pdu));
    nvmetcp::H2cData overlapping = pdu;
    overlapping.data_seq = 1;
    error = controller.receive_h2c_data(overlapping);
    CHECK(error.failed);
    CHECK(error.status == nvmetcp::FatalErrorStatus::DataOutOfRange);

    pdu.data_offset = 4096;
    pdu.data_seq = 1;
    pdu.data = make_bytes(4096, 34);
    pdu.last_pdu = true;
    CHECK(!controller.receive_h2c_data(pdu));
    CHECK(controller.complete());

    nvmetcp::WriteCommandConfig last_config = config;
    nvmetcp::R2TController last_controller(last_config);
    CHECK(!last_controller.issue_r2t(r2t, kTotal));
    nvmetcp::H2cData early_last;
    early_last.cccid = kCccid;
    early_last.ttag = r2t.ttag;
    early_last.data_offset = 0;
    early_last.data_seq = 0;
    early_last.last_pdu = true;
    early_last.data = make_bytes(4096, 35);
    error = last_controller.receive_h2c_data(early_last);
    CHECK(error.failed);
    CHECK(error.status == nvmetcp::FatalErrorStatus::DataOutOfRange);

    nvmetcp::HostWriteTransfer host(kCccid, kTotal, 4096, 1);
    CHECK(!host.accept_r2t(nvmetcp::R2t{kCccid, 1, 0, 4096}));
    CHECK(!host.accept_r2t(nvmetcp::R2t{kCccid, 2, 4096, 4096}));
    const std::vector<nvmetcp::H2cData> generated =
        host.build_h2c_data(payload);
    CHECK_EQ(generated.size(), static_cast<std::size_t>(2));
    CHECK(generated[1].last_pdu);
    nvmetcp::R2TController sequence_controller(config);
    CHECK(!sequence_controller.issue_r2t(r2t, kTotal));
    nvmetcp::H2cData wrong_sequence = generated[0];
    wrong_sequence.data_seq = 1;
    error = sequence_controller.receive_h2c_data(wrong_sequence);
    CHECK(error.failed);
    CHECK(error.status == nvmetcp::FatalErrorStatus::PduSequenceError);
}

void test_c2h_reassembly() {
    constexpr std::uint16_t kCccid = 0x1234;
    constexpr std::uint16_t kTtag = 0x2222;
    constexpr std::uint32_t kTotal = 10000;
    const Bytes payload = make_bytes(kTotal, 41);

    nvmetcp::C2HDataAssembler assembler(kCccid, kTotal, kTtag, true);

    nvmetcp::C2hData last{};
    last.cccid = kCccid;
    last.ttag = kTtag;
    last.data_offset = 8192;
    last.data.assign(payload.begin() + 8192, payload.end());
    last.last_pdu = true;
    CHECK(!assembler.consume(last));
    CHECK(assembler.saw_last_pdu());
    CHECK(!assembler.data_complete());
    CHECK(!assembler.command_complete());

    nvmetcp::C2hData first{};
    first.cccid = kCccid;
    first.ttag = kTtag;
    first.data_offset = 4096;
    first.data.assign(payload.begin() + 4096, payload.begin() + 8192);
    CHECK(!assembler.consume(first));

    nvmetcp::C2hData beginning{};
    beginning.cccid = kCccid;
    beginning.ttag = kTtag;
    beginning.data_offset = 0;
    beginning.data.assign(payload.begin(), payload.begin() + 4096);
    CHECK(!assembler.consume(beginning));
    CHECK(assembler.data_complete());
    CHECK(!assembler.command_complete());
    CHECK(!assembler.accept_capsule_resp(nvmetcp::CapsuleResp{}));
    CHECK(assembler.command_complete());
    CHECK(!assembler.implicit_success());
    CHECK(assembler.data() == payload);

    nvmetcp::C2HDataAssembler implicit(kCccid, kTotal, kTtag, true);
    nvmetcp::C2hData part;
    part.cccid = kCccid;
    part.ttag = kTtag;
    part.data_offset = 4096;
    part.data.assign(payload.begin() + 4096, payload.begin() + 8192);
    CHECK(!implicit.consume(part));
    part.data_offset = 0;
    part.data.assign(payload.begin(), payload.begin() + 4096);
    CHECK(!implicit.consume(part));
    part.data_offset = 8192;
    part.data.assign(payload.begin() + 8192, payload.end());
    part.last_pdu = true;
    part.success = true;
    CHECK(!implicit.consume(part));
    CHECK(implicit.command_complete());
    CHECK(implicit.implicit_success());
    CHECK(implicit.data() == payload);

    nvmetcp::C2HDataAssembler hole(kCccid, kTotal, kTtag, true);
    nvmetcp::C2hData gap;
    gap.cccid = kCccid;
    gap.ttag = kTtag;
    gap.data_offset = 0;
    gap.data.assign(payload.begin(), payload.begin() + 4096);
    CHECK(!hole.consume(gap));
    gap.data_offset = 8192;
    gap.data.assign(payload.begin() + 8192, payload.end());
    gap.last_pdu = true;
    gap.success = true;
    const nvmetcp::FlowError hole_error = hole.consume(gap);
    CHECK(hole_error.failed);
    CHECK(hole_error.status ==
          nvmetcp::FatalErrorStatus::DataOutOfRange);
    CHECK(hole.failed());
    CHECK(!hole.command_complete());
    const Bytes hole_term = nvmetcp::encode_flow_error_term_request(
        hole_error, nvmetcp::LocalSide::Host);
    nvmetcp::StreamParser hole_term_parser;
    const std::vector<nvmetcp::ParseEvent> hole_term_events =
        hole_term_parser.feed(hole_term);
    CHECK_EQ(hole_term_events.size(), static_cast<std::size_t>(1));
    if (!hole_term_events.empty()) {
        const nvmetcp::TermReq decoded_hole_term =
            nvmetcp::decode_term_req(hole_term_events[0].pdu);
        CHECK(decoded_hole_term.fatal_error_status ==
              nvmetcp::FatalErrorStatus::DataOutOfRange);
    }

    nvmetcp::C2HDataAssembler overlap(kCccid, kTotal, kTtag, true);
    nvmetcp::C2hData overlap_first;
    overlap_first.cccid = kCccid;
    overlap_first.ttag = kTtag;
    overlap_first.data_offset = 0;
    overlap_first.data.assign(payload.begin(), payload.begin() + 4096);
    CHECK(!overlap.consume(overlap_first));
    nvmetcp::C2hData overlap_second = overlap_first;
    overlap_second.data_offset = 2048;
    overlap_second.data.assign(payload.begin() + 2048,
                               payload.begin() + 6144);
    const nvmetcp::FlowError overlap_error = overlap.consume(overlap_second);
    CHECK(overlap_error.failed);
    CHECK(overlap_error.status ==
          nvmetcp::FatalErrorStatus::DataOutOfRange);

    nvmetcp::C2HDataAssembler flags(kCccid, kTotal, kTtag, true);
    nvmetcp::C2hData bad_flags;
    bad_flags.cccid = kCccid;
    bad_flags.ttag = kTtag;
    bad_flags.data_offset = 0;
    bad_flags.data = make_bytes(100, 42);
    bad_flags.success = true;
    const nvmetcp::FlowError flag_error = flags.consume(bad_flags);
    CHECK(flag_error.failed);
    CHECK(flag_error.status ==
          nvmetcp::FatalErrorStatus::InvalidPduHeader);
}

void test_padding_and_optional_digest_combinations() {
    nvmetcp::CapsuleCmd command;
    command.command = make_array<64>(51);
    command.in_capsule_data = make_bytes(3, 52);

    nvmetcp::EncodingOptions options;
    options.header_digest = true;
    options.data_digest = false;
    options.pdu_data_alignment = 8;
    const Bytes pdu = nvmetcp::encode_capsule_cmd(command, options);
    const std::uint8_t pdo = pdu[3];
    const std::uint8_t hlen = pdu[2];
    CHECK_EQ(static_cast<std::uint32_t>(pdo) % 8U, 0U);
    CHECK(pdo >= static_cast<std::uint8_t>(hlen + 4U));
    CHECK_EQ(read_u32(pdu, 4),
             static_cast<std::uint32_t>(pdo + 3U));

    nvmetcp::ParserConfig config;
    config.header_digest = true;
    config.data_digest = false;
    config.pdu_data_alignment = 8;
    nvmetcp::StreamParser parser(config);
    const std::vector<nvmetcp::ParseEvent> events = parser.feed(pdu);
    CHECK_EQ(events.size(), static_cast<std::size_t>(1));
    if (!events.empty() && events[0].kind == nvmetcp::ParseEvent::Kind::Pdu) {
        CHECK_EQ(events[0].pdu.padding_length, 4U);
        CHECK(!events[0].pdu.has_data_digest);
    }
}

void test_randomized_tcp_chunking() {
    nvmetcp::EncodingOptions options;
    options.header_digest = true;
    options.data_digest = true;

    Bytes stream;
    for (std::uint16_t index = 0; index < 12U; ++index) {
        if ((index % 3U) == 0U) {
            nvmetcp::R2t r2t{index, static_cast<std::uint16_t>(index + 1U),
                             static_cast<std::uint32_t>(index) * 4096U,
                             4096};
            append(stream, nvmetcp::encode_r2t(r2t, options));
        } else {
            nvmetcp::H2cData h2c;
            h2c.cccid = index;
            h2c.ttag = static_cast<std::uint16_t>(index + 1U);
            h2c.data_offset = static_cast<std::uint32_t>(index) * 257U;
            h2c.data_seq = index;
            h2c.last_pdu = (index == 11U);
            h2c.data = make_bytes(
                static_cast<std::size_t>(31U + index),
                static_cast<std::uint8_t>(index));
            append(stream, nvmetcp::encode_h2c_data(h2c, options));
        }
    }

    nvmetcp::ParserConfig config;
    config.header_digest = true;
    config.data_digest = true;
    nvmetcp::StreamParser parser(config);
    std::uint32_t random_state = 0x12345678U;
    std::size_t offset = 0;
    std::size_t pdu_count = 0;
    while (offset < stream.size()) {
        random_state = random_state * 1664525U + 1013904223U;
        const std::size_t chunk =
            1U + static_cast<std::size_t>(random_state % 23U);
        const std::size_t remaining = stream.size() - offset;
        const std::size_t amount = std::min(chunk, remaining);
        const std::vector<nvmetcp::ParseEvent> events =
            parser.feed(stream.data() + offset, amount);
        pdu_count += collect_pdus(events).size();
        offset += amount;
    }
    CHECK(!parser.failed());
    CHECK_EQ(pdu_count, static_cast<std::size_t>(12));
    CHECK_EQ(parser.buffered_bytes(), static_cast<std::size_t>(0));
}

} // namespace

int main() {
    test_crc32c();
    test_codec_round_trips();
    test_byte_by_byte_stream_and_coalescing();
    test_header_and_data_digest_tamper();
    test_invalid_layouts_terminate_immediately();
    test_connection_negotiation();
    test_r2t_write_flow_and_limits();
    test_r2t_sequence_and_h2c_validation();
    test_c2h_reassembly();
    test_padding_and_optional_digest_combinations();
    test_randomized_tcp_chunking();

    if (failures != 0) {
        std::cerr << failures << " test checks failed\n";
        return 1;
    }
    std::cout << "all nvmetcp tests passed\n";
    return 0;
}
