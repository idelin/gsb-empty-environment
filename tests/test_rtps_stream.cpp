#include "rtps_stream/rtps_stream.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <random>
#include <span>
#include <string>
#include <vector>

using rtps_stream::Decoder;
using rtps_stream::EventHandler;
using rtps_stream::FinishReport;
using rtps_stream::FinishStatus;
using rtps_stream::SubmessageKind;

using Bytes = std::vector<std::uint8_t>;

namespace {

int g_failures = 0;

#define CHECK(condition)                                                                          \
    do {                                                                                         \
        if (!(condition)) {                                                                      \
            std::cerr << "CHECK failed: " #condition " at " __FILE__ ":" << __LINE__ << '\n';   \
            ++g_failures;                                                                        \
        }                                                                                        \
    } while (false)

void appendU16(Bytes& out, std::uint16_t value, bool little_endian) {
    if (little_endian) {
        out.push_back(static_cast<std::uint8_t>(value & 0xffU));
        out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xffU));
    } else {
        out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xffU));
        out.push_back(static_cast<std::uint8_t>(value & 0xffU));
    }
}

void appendU32(Bytes& out, std::uint32_t value, bool little_endian) {
    for (int i = 0; i < 4; ++i) {
        const int shift = little_endian ? (8 * i) : (24 - 8 * i);
        out.push_back(static_cast<std::uint8_t>((value >> shift) & 0xffU));
    }
}

void appendSequence(Bytes& out, std::uint64_t value, bool little_endian) {
    appendU32(out, static_cast<std::uint32_t>(value >> 32), little_endian);
    appendU32(out, static_cast<std::uint32_t>(value & 0xffffffffULL), little_endian);
}

void appendBytes(Bytes& out, const Bytes& bytes) {
    out.insert(out.end(), bytes.begin(), bytes.end());
}

Bytes rtpsHeader(std::uint8_t seed = 0) {
    Bytes header;
    header.insert(header.end(), {'R', 'T', 'P', 'S'});
    header.push_back(2);
    header.push_back(5);
    header.push_back(0x00);
    header.push_back(0x01);
    for (int i = 0; i < 12; ++i) {
        header.push_back(static_cast<std::uint8_t>(0x10 + i + seed));
    }
    return header;
}

void appendSubmessageHeader(Bytes& out, std::uint8_t id, std::uint8_t flags,
                            std::uint16_t length, bool little_endian) {
    out.push_back(id);
    out.push_back(flags);
    appendU16(out, length, little_endian);
}

Bytes submessage(std::uint8_t id, std::uint8_t flags, const Bytes& body,
                bool little_endian) {
    Bytes result;
    appendSubmessageHeader(result, id, flags, static_cast<std::uint16_t>(body.size()),
                           little_endian);
    appendBytes(result, body);
    return result;
}

Bytes entityId(std::uint8_t a, std::uint8_t b, std::uint8_t c, std::uint8_t d) {
    return Bytes{a, b, c, d};
}

Bytes padSubmessage(bool little_endian = true, std::uint16_t body_size = 0) {
    Bytes body(body_size, 0x5a);
    const std::uint8_t flags = little_endian ? 0x01U : 0x00U;
    return submessage(0x01, flags, body, little_endian);
}

Bytes heartbeat(bool little_endian) {
    Bytes body;
    appendBytes(body, entityId(0, 0, 1, 0xc1));
    appendBytes(body, entityId(0, 0, 1, 0xc2));
    appendSequence(body, 1, little_endian);
    appendSequence(body, 9, little_endian);
    appendU32(body, 42, little_endian);
    const std::uint8_t flags = static_cast<std::uint8_t>((little_endian ? 0x01U : 0U) | 0x02U);
    return submessage(0x07, flags, body, little_endian);
}

Bytes ackNack(bool little_endian) {
    Bytes body;
    appendBytes(body, entityId(0, 0, 1, 0xc1));
    appendBytes(body, entityId(0, 0, 1, 0xc2));
    appendSequence(body, 1, little_endian);
    appendU32(body, 20, little_endian);
    appendBytes(body, Bytes{0xff, 0x00, 0x00, 0x00});
    appendU32(body, 7, little_endian);
    const std::uint8_t flags = static_cast<std::uint8_t>((little_endian ? 0x01U : 0U) | 0x02U);
    return submessage(0x06, flags, body, little_endian);
}

Bytes gap(bool little_endian) {
    Bytes body;
    appendBytes(body, entityId(0, 0, 1, 0xc1));
    appendBytes(body, entityId(0, 0, 1, 0xc2));
    appendSequence(body, 1, little_endian);
    appendSequence(body, 10, little_endian);
    const std::uint8_t flags = little_endian ? 0x01U : 0x00U;
    return submessage(0x08, flags, body, little_endian);
}

Bytes infoTs(bool little_endian) {
    Bytes body;
    appendU32(body, 1723331305U, little_endian);
    appendU32(body, 123456789U, little_endian);
    const std::uint8_t flags = little_endian ? 0x01U : 0x00U;
    return submessage(0x09, flags, body, little_endian);
}

Bytes infoDst() {
    Bytes body{0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x2b};
    return submessage(0x0e, 0x01, body, true);
}

Bytes parameter(std::uint16_t id, const Bytes& value, bool little_endian) {
    Bytes result;
    appendU16(result, id, little_endian);
    appendU16(result, static_cast<std::uint16_t>(value.size()), little_endian);
    appendBytes(result, value);
    return result;
}

Bytes sentinel(bool little_endian) {
    return parameter(0x0001, {}, little_endian);
}

Bytes patternPayload(std::size_t size, std::uint8_t seed = 1) {
    Bytes payload(size);
    for (std::size_t i = 0; i < size; ++i) {
        payload[i] = static_cast<std::uint8_t>((i * 37U + seed * 17U) & 0xffU);
    }
    return payload;
}

Bytes dataSubmessage(bool little_endian, bool fragmented, bool with_qos,
                    const Bytes& payload) {
    Bytes body;
    appendU16(body, 0x0000, little_endian);
    appendU16(body, fragmented ? 28U : 16U, little_endian);
    appendBytes(body, entityId(0, 0, 1, 0xc1));
    appendBytes(body, entityId(0, 0, 1, 0xc2));
    appendSequence(body, 12345, little_endian);

    if (fragmented) {
        appendU32(body, 1, little_endian);
        appendU16(body, 1, little_endian);
        appendU16(body, static_cast<std::uint16_t>(payload.size()), little_endian);
        appendU32(body, static_cast<std::uint32_t>(payload.size()), little_endian);
    }

    if (with_qos) {
        appendBytes(body, parameter(0x002c, Bytes{0x10, 0x20, 0x30, 0x40}, little_endian));
        appendBytes(body, parameter(0x0123, patternPayload(8, 2), little_endian));
        appendBytes(body, sentinel(little_endian));
    }
    appendBytes(body, payload);

    std::uint8_t flags = 0;
    if (little_endian) {
        flags |= 0x01U;
    }
    if (with_qos) {
        flags |= 0x02U;
    }
    if (!payload.empty()) {
        flags |= 0x04U;
    }
    return submessage(fragmented ? 0x16U : 0x15U, flags, body, little_endian);
}

std::string hex(const std::uint8_t* data, std::size_t size) {
    static const char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(size * 2);
    for (std::size_t i = 0; i < size; ++i) {
        result.push_back(digits[data[i] >> 4]);
        result.push_back(digits[data[i] & 0x0f]);
    }
    return result;
}

class RecordingHandler final : public EventHandler {
public:
    std::vector<std::string> trace;
    Bytes parameter_data;
    Bytes payload_data;
    std::vector<rtps_stream::DecodeError> errors;

    void on_header(const rtps_stream::HeaderEvent& e) override {
        trace.push_back("HEADER off=" + std::to_string(e.offset) + " version=" +
                        std::to_string(e.major_version) + "." + std::to_string(e.minor_version) +
                        " vendor=" + hex(e.vendor_id.data(), e.vendor_id.size()) +
                        " prefix=" + hex(e.guid_prefix.data(), e.guid_prefix.size()) +
                        " rtps25=" + (e.rtps_2_5 ? "1" : "0"));
    }

    void on_submessage_start(const rtps_stream::SubmessageEvent& e) override {
        trace.push_back("SUB off=" + std::to_string(e.offset) +
                        " lenoff=" + std::to_string(e.length_offset) +
                        " body=" + std::to_string(e.body_offset) +
                        " end=" + std::to_string(e.end_offset) + " id=" +
                        std::to_string(static_cast<unsigned>(e.id)) + " flags=" +
                        std::to_string(static_cast<unsigned>(e.flags)) + " len=" +
                        std::to_string(e.length) + " le=" + (e.little_endian ? "1" : "0") +
                        " kind=" + rtps_stream::toString(e.kind));
    }

    void on_control(const rtps_stream::ControlInfo& c) override {
        std::string line = "CONTROL kind=";
        line += rtps_stream::toString(c.kind);
        line += " reader=" + hex(c.reader_id.data(), c.reader_id.size());
        line += " writer=" + hex(c.writer_id.data(), c.writer_id.size());
        line += " seq1=" + std::to_string(c.first_sequence);
        line += " seq2=" + std::to_string(c.second_sequence);
        line += " count=" + std::to_string(c.count);
        if (c.timestamp_present) {
            line += " ts=" + std::to_string(c.timestamp_seconds) + "." +
                    std::to_string(c.timestamp_fraction);
        }
        if (c.kind == SubmessageKind::InfoDst) {
            line += " prefix=" + hex(c.guid_prefix.data(), c.guid_prefix.size());
        }
        if (c.kind == SubmessageKind::AckNack) {
            line += " base=" + std::to_string(c.first_sequence);
            line += " numbits=" + std::to_string(c.bitmap_num_bits);
            line += " bitmap=" + hex(c.bitmap_data, c.bitmap_size);
        }
        trace.push_back(line);
    }

    void on_data_start(const rtps_stream::DataInfo& d) override {
        trace.push_back("DATA kind=" + std::string(rtps_stream::toString(d.kind)) +
                        " off=" + std::to_string(d.submessage_offset) +
                        " flags=" + std::to_string(static_cast<unsigned>(d.flags)) +
                        " extra=" + std::to_string(d.extra_flags) +
                        " qosdist=" + std::to_string(d.octets_to_inline_qos) +
                        " reader=" + hex(d.reader_id.data(), d.reader_id.size()) +
                        " writer=" + hex(d.writer_id.data(), d.writer_id.size()) +
                        " sn=" + std::to_string(d.writer_sequence_number) +
                        " qos=" + (d.inline_qos_present ? "1" : "0") +
                        " payloadflag=" + (d.payload_flag ? "1" : "0") +
                        " key=" + (d.key_flag ? "1" : "0") +
                        " qosboundary=" + std::to_string(d.qos_boundary_offset) +
                        " fragstart=" + std::to_string(d.fragment_starting_number) +
                        " fragcount=" + std::to_string(d.fragments_in_submessage) +
                        " fragsize=" + std::to_string(d.fragment_size) +
                        " samplesize=" + std::to_string(d.sample_size));
    }

    void on_parameter(const rtps_stream::ParameterEvent& p) override {
        trace.push_back("PARAM off=" + std::to_string(p.offset) +
                        " valueoff=" + std::to_string(p.value_offset) + " id=" +
                        std::to_string(p.id) + " len=" + std::to_string(p.length) +
                        " sentinel=" + (p.sentinel ? "1" : "0") +
                        " pad=" + (p.pad ? "1" : "0"));
    }

    void on_parameter_data(const rtps_stream::ByteChunkEvent& e) override {
        const auto* begin = reinterpret_cast<const std::uint8_t*>(e.data);
        parameter_data.insert(parameter_data.end(), begin, begin + e.size);
    }

    void on_payload_start(const rtps_stream::PayloadInfo& p) override {
        trace.push_back("PAYLOAD_START off=" + std::to_string(p.offset) +
                        " len=" + std::to_string(p.length) +
                        " frag=" + (p.is_data_fragment ? "1" : "0"));
    }

    void on_payload_data(const rtps_stream::ByteChunkEvent& e) override {
        const auto* begin = reinterpret_cast<const std::uint8_t*>(e.data);
        payload_data.insert(payload_data.end(), begin, begin + e.size);
    }

    void on_submessage_end(const rtps_stream::SubmessageEndEvent& e) override {
        trace.push_back("SUB_END off=" + std::to_string(e.offset) +
                        " end=" + std::to_string(e.end_offset) +
                        " body=" + std::to_string(e.body_length));
    }

    void on_error(const rtps_stream::DecodeError& e) override {
        errors.push_back(e);
        trace.push_back("ERROR code=" + std::string(rtps_stream::toString(e.code)) +
                        " off=" + std::to_string(e.offset) +
                        " end=" + std::to_string(e.end_offset) +
                        " expected=" + std::to_string(e.expected) +
                        " actual=" + std::to_string(e.actual) + " message=" + e.message);
    }

    void on_recovery(const rtps_stream::RecoveryEvent& e) override {
        trace.push_back("RECOVERY magic=" + std::to_string(e.magic_offset) +
                        " previous=" + std::to_string(e.previous_error_offset) +
                        " index=" + std::to_string(e.recovery_index));
    }
};

struct RunResult {
    FinishReport report;
    RecordingHandler recorder;
};

RunResult runChunked(const Bytes& input, std::size_t chunk_size) {
    RunResult result;
    Decoder decoder(result.recorder);
    const std::size_t step = chunk_size == 0 ? input.size() : chunk_size;
    for (std::size_t offset = 0; offset < input.size(); offset += step) {
        const std::size_t size = std::min(step, input.size() - offset);
        decoder.feed(std::span<const std::byte>(
            reinterpret_cast<const std::byte*>(input.data() + offset), size));
    }
    result.report = decoder.finish();
    return result;
}

bool traceContains(const RecordingHandler& recorder, const std::string& needle) {
    for (const std::string& line : recorder.trace) {
        if (line.find(needle) != std::string::npos) {
            return true;
        }
    }
    return false;
}

void expectEquivalent(const RunResult& whole, const RunResult& chunked, const char* label) {
    const int failures_before = g_failures;
    CHECK(whole.report.status == chunked.report.status);
    CHECK(whole.report.total_bytes == chunked.report.total_bytes);
    CHECK(whole.report.frame_count == chunked.report.frame_count);
    CHECK(whole.report.submessage_count == chunked.report.submessage_count);
    CHECK(whole.report.parameter_count == chunked.report.parameter_count);
    CHECK(whole.report.parameter_bytes == chunked.report.parameter_bytes);
    CHECK(whole.report.payload_bytes == chunked.report.payload_bytes);
    CHECK(whole.report.skipped_bytes == chunked.report.skipped_bytes);
    CHECK(whole.report.error_count == chunked.report.error_count);
    CHECK(whole.report.recovery_count == chunked.report.recovery_count);
    CHECK(whole.recorder.trace == chunked.recorder.trace);
    CHECK(whole.recorder.parameter_data == chunked.recorder.parameter_data);
    CHECK(whole.recorder.payload_data == chunked.recorder.payload_data);
    if (whole.report.last_error.has_value() && chunked.report.last_error.has_value()) {
        const auto& a = *whole.report.last_error;
        const auto& b = *chunked.report.last_error;
        CHECK(a.code == b.code);
        CHECK(a.offset == b.offset);
        CHECK(a.end_offset == b.end_offset);
        CHECK(a.expected == b.expected);
        CHECK(a.actual == b.actual);
        CHECK(a.message == b.message);
    } else {
        CHECK(whole.report.last_error.has_value() == chunked.report.last_error.has_value());
    }
    if (g_failures > failures_before) {
        std::cerr << "Chunk equivalence mismatch for " << label << " failures=" << g_failures
                  << '\n';
    }
}

Bytes buildComplexStream() {
    Bytes stream = rtpsHeader(0);
    appendBytes(stream, infoTs(true));
    appendBytes(stream, padSubmessage(true, 0));
    appendBytes(stream, heartbeat(true));
    appendBytes(stream, ackNack(true));
    appendBytes(stream, gap(false));
    appendBytes(stream, infoDst());
    appendBytes(stream, dataSubmessage(true, false, true, patternPayload(64, 3)));
    appendBytes(stream, dataSubmessage(false, true, false, patternPayload(128, 4)));

    Bytes unknown_body{0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
    appendBytes(stream, submessage(0x7f, 0x01, unknown_body, true));
    appendBytes(stream, padSubmessage(true, 4));

    appendBytes(stream, rtpsHeader(7));
    appendBytes(stream, dataSubmessage(true, false, false, patternPayload(256, 9)));
    return stream;
}

void testEmptyAndEmptyFrame() {
    RunResult empty = runChunked(Bytes{}, 1);
    CHECK(empty.report.status == FinishStatus::EmptyStream);
    CHECK(empty.report.total_bytes == 0);
    CHECK(empty.recorder.trace.empty());

    Bytes frame = rtpsHeader();
    RunResult whole = runChunked(frame, 0);
    CHECK(whole.report.status == FinishStatus::EmptyFrame);
    CHECK(whole.report.frame_count == 1);
    CHECK(whole.report.submessage_count == 0);
    CHECK(whole.recorder.trace.size() == 1);
    CHECK(whole.recorder.trace[0].find("version=2.5") != std::string::npos);

    RunResult one_byte = runChunked(frame, 1);
    expectEquivalent(whole, one_byte, "empty-frame-byte");
}

void testTruncation() {
    Bytes truncated_header = rtpsHeader();
    truncated_header.resize(10);
    RunResult r = runChunked(truncated_header, 1);
    CHECK(r.report.status == FinishStatus::Truncated);
    CHECK(r.report.last_error.has_value());
    CHECK(r.report.last_error->code == rtps_stream::ErrorCode::TruncatedHeader);
    CHECK(r.report.last_error->offset == 0);
    CHECK(r.report.last_error->end_offset == 20);
    CHECK(r.report.last_error->actual == 10);

    Bytes truncated_subheader = rtpsHeader();
    truncated_subheader.push_back(0x01);
    truncated_subheader.push_back(0x01);
    RunResult sh = runChunked(truncated_subheader, 1);
    CHECK(sh.report.status == FinishStatus::Truncated);
    CHECK(sh.report.last_error->code ==
          rtps_stream::ErrorCode::TruncatedSubmessageHeader);
    CHECK(sh.report.last_error->offset == 20);
    CHECK(sh.report.last_error->end_offset == 24);

    Bytes truncated_body = rtpsHeader();
    appendSubmessageHeader(truncated_body, 0x01, 0x01, 16, true);
    appendBytes(truncated_body, Bytes{0x01, 0x02, 0x03, 0x04});
    RunResult body = runChunked(truncated_body, 2);
    CHECK(body.report.status == FinishStatus::Truncated);
    CHECK(body.report.last_error->code ==
          rtps_stream::ErrorCode::TruncatedSubmessageBody);
    CHECK(body.report.last_error->offset == 20);
    CHECK(body.report.last_error->end_offset == 40);
    CHECK(body.report.last_error->actual == 4);
}

void testInvalidMagicAndRecovery() {
    Bytes stream{'X', 'Y', 'Z', 'Q'};
    appendBytes(stream, rtpsHeader());
    appendBytes(stream, padSubmessage());

    RunResult whole = runChunked(stream, 0);
    CHECK(whole.report.status == FinishStatus::CompleteWithErrors);
    CHECK(whole.report.error_count >= 1);
    CHECK(whole.recorder.errors[0].code == rtps_stream::ErrorCode::InvalidMagic);
    CHECK(whole.recorder.errors[0].offset == 0);
    CHECK(whole.report.recovery_count == 1);
    CHECK(traceContains(whole.recorder, "kind=PAD"));

    for (std::size_t chunk : {1U, 2U, 3U, 5U, 7U, 16U}) {
        RunResult split = runChunked(stream, chunk);
        expectEquivalent(whole, split, "invalid-magic-recovery");
    }
}

void testBadAlignmentRecovery() {
    Bytes stream = rtpsHeader();
    appendSubmessageHeader(stream, 0x01, 0x01, 2, true);
    appendBytes(stream, Bytes{0x00, 0x00});  // declared two body bytes
    appendBytes(stream, Bytes{0x4e, 0x4f, 0x50, 0x51});  // unrelated garbage
    appendBytes(stream, rtpsHeader(3));
    appendBytes(stream, padSubmessage());

    RunResult whole = runChunked(stream, 0);
    CHECK(whole.report.status == FinishStatus::CompleteWithErrors);
    CHECK(whole.report.last_error.has_value());
    CHECK(whole.report.last_error->code ==
          rtps_stream::ErrorCode::BadLengthAlignment);
    CHECK(whole.report.last_error->offset == 22);
    CHECK(whole.report.last_error->actual == 2);
    CHECK(whole.report.recovery_count == 1);
    CHECK(whole.report.frame_count == 2);
    CHECK(traceContains(whole.recorder, "kind=PAD"));

    for (std::size_t chunk : {1U, 2U, 3U, 4U, 8U, 31U}) {
        RunResult split = runChunked(stream, chunk);
        expectEquivalent(whole, split, "bad-alignment-recovery");
    }
}

void testNestedOutOfRange() {
    Bytes ack_body;
    appendBytes(ack_body, entityId(0, 0, 1, 0xc1));
    appendBytes(ack_body, entityId(0, 0, 1, 0xc2));
    appendSequence(ack_body, 1, true);
    appendU32(ack_body, 256, true);  // claims 32 bitmap words / 128 bytes
    appendU32(ack_body, 0, true);   // only part of the declared 24-byte body
    Bytes stream = rtpsHeader();
    appendBytes(stream, submessage(0x06, 0x01, ack_body, true));
    appendBytes(stream, padSubmessage());

    RunResult r = runChunked(stream, 1);
    CHECK(r.report.error_count >= 1);
    CHECK(r.recorder.errors[0].code ==
          rtps_stream::ErrorCode::InvalidAckNackBitmap);
    CHECK(r.recorder.errors[0].offset == 40);
    CHECK(r.report.submessage_count == 2);
    CHECK(traceContains(r.recorder, "kind=PAD"));

    Bytes param_stream = rtpsHeader();
    Bytes data_body;
    appendU16(data_body, 0, true);
    appendU16(data_body, 16, true);
    appendBytes(data_body, entityId(0, 0, 1, 0xc1));
    appendBytes(data_body, entityId(0, 0, 1, 0xc2));
    appendSequence(data_body, 1, true);
    appendU16(data_body, 0x1234, true);
    appendU16(data_body, 100, true);
    appendBytes(data_body, Bytes(8, 0x77));
    appendBytes(param_stream, submessage(0x15, 0x03, data_body, true));
    appendBytes(param_stream, padSubmessage());

    RunResult p = runChunked(param_stream, 3);
    CHECK(p.recorder.errors[0].code ==
          rtps_stream::ErrorCode::InvalidParameterList);
    CHECK(p.recorder.errors[0].offset == 46);
    CHECK(p.report.submessage_count == 2);
    CHECK(traceContains(p.recorder, "kind=PAD"));
}

void testComplexChunkEquivalenceAndFields() {
    Bytes stream = buildComplexStream();
    RunResult whole = runChunked(stream, 0);
    CHECK(whole.report.status == FinishStatus::Complete);
    CHECK(whole.report.frame_count == 2);
    CHECK(whole.report.submessage_count == 11);
    CHECK(whole.report.error_count == 0);
    CHECK(whole.report.parameter_count == 3);  // two parameters plus sentinel

    Bytes expected_payload;
    appendBytes(expected_payload, patternPayload(64, 3));
    appendBytes(expected_payload, patternPayload(128, 4));
    appendBytes(expected_payload, patternPayload(256, 9));
    CHECK(whole.recorder.payload_data == expected_payload);

    std::size_t expected_payload_bytes = 64 + 128 + 256;
    CHECK(whole.report.payload_bytes == expected_payload_bytes);

    bool saw_le_heartbeat = false;
    bool saw_be_gap = false;
    bool saw_ack_bitmap = false;
    bool saw_dst_prefix = false;
    bool saw_frag = false;
    for (const std::string& line : whole.recorder.trace) {
        if (line.rfind("CONTROL kind=HEARTBEAT", 0) == 0) {
            CHECK(line.find("seq1=1") != std::string::npos);
            CHECK(line.find("seq2=9") != std::string::npos);
            CHECK(line.find("count=42") != std::string::npos);
            saw_le_heartbeat = true;
        }
        if (line.rfind("CONTROL kind=GAP", 0) == 0) {
            CHECK(line.find("seq1=1") != std::string::npos);
            CHECK(line.find("seq2=10") != std::string::npos);
            saw_be_gap = true;
        }
        if (line.rfind("CONTROL kind=ACKNACK", 0) == 0) {
            CHECK(line.find("numbits=20") != std::string::npos);
            CHECK(line.find("bitmap=ff000000") != std::string::npos);
            saw_ack_bitmap = true;
        }
        if (line.rfind("CONTROL kind=INFO_DST", 0) == 0) {
            CHECK(line.find("prefix=202122232425262728292a2b") != std::string::npos);
            saw_dst_prefix = true;
        }
        if (line.rfind("DATA kind=DATA_FRAG", 0) == 0) {
            CHECK(line.find("fragstart=1") != std::string::npos);
            CHECK(line.find("fragcount=1") != std::string::npos);
            CHECK(line.find("fragsize=128") != std::string::npos);
            CHECK(line.find("samplesize=128") != std::string::npos);
            saw_frag = true;
        }
    }
    CHECK(saw_le_heartbeat);
    CHECK(saw_be_gap);
    CHECK(saw_ack_bitmap);
    CHECK(saw_dst_prefix);
    CHECK(saw_frag);

    const std::size_t chunk_sizes[] = {1, 2, 3, 4, 5, 7, 8, 13, 16, 31, 64, 127, 256, 1024, 4096};
    for (std::size_t chunk : chunk_sizes) {
        RunResult split = runChunked(stream, chunk);
        expectEquivalent(whole, split, "complex");
    }

    for (std::size_t chunk : {1U, 2U, 3U, 7U, 64U}) {
        RunResult empty_frame = runChunked(rtpsHeader(), chunk);
        expectEquivalent(runChunked(rtpsHeader(), 0), empty_frame, "header-only");
    }
}

void testLargeStreamingPayloadDoesNotBuffer() {
    constexpr std::size_t payload_size = 60000;
    constexpr std::size_t frame_count = 16;
    const Bytes payload = patternPayload(payload_size, 11);
    Bytes stream = rtpsHeader();
    Bytes expected_payload;
    for (std::size_t frame = 0; frame < frame_count; ++frame) {
        appendBytes(stream, dataSubmessage(true, false, false, payload));
        appendBytes(expected_payload, payload);
    }

    RunResult r = runChunked(stream, 4096);
    CHECK(r.report.status == FinishStatus::Complete);
    CHECK(r.report.submessage_count == frame_count);
    CHECK(r.report.payload_bytes == payload_size * frame_count);
    CHECK(r.recorder.payload_data == expected_payload);
}

void testRandomChunkEquivalence() {
    std::mt19937 rng(0x52545053U);
    const std::size_t chunk_choices[] = {1, 2, 3, 4, 5, 7, 8, 13, 16, 31, 64, 127, 256};

    for (unsigned iteration = 0; iteration < 250; ++iteration) {
        Bytes stream = rtpsHeader(static_cast<std::uint8_t>(rng() & 0xffU));
        const std::size_t submessage_count = 1 + (rng() % 14U);

        for (std::size_t index = 0; index < submessage_count; ++index) {
            const bool little_endian = (rng() & 1U) != 0;
            switch (rng() % 9U) {
                case 0: appendBytes(stream, infoTs(little_endian)); break;
                case 1: appendBytes(stream, padSubmessage(little_endian, 4U * (rng() % 5U))); break;
                case 2: appendBytes(stream, heartbeat(little_endian)); break;
                case 3: appendBytes(stream, ackNack(little_endian)); break;
                case 4: appendBytes(stream, gap(little_endian)); break;
                case 5: appendBytes(stream, infoDst()); break;
                case 6: {
                    const std::size_t payload_size = 4U * (rng() % 80U);
                    appendBytes(stream, dataSubmessage(little_endian, false, (rng() & 1U) != 0,
                                                       patternPayload(payload_size, static_cast<std::uint8_t>(iteration))));
                    break;
                }
                case 7: {
                    const std::size_t payload_size = 4U * (1U + rng() % 250U);
                    appendBytes(stream, dataSubmessage(little_endian, true, (rng() & 1U) != 0,
                                                       patternPayload(payload_size, static_cast<std::uint8_t>(iteration + 1U))));
                    break;
                }
                default: {
                    Bytes body(4U * (1U + rng() % 8U));
                    for (auto& byte : body) {
                        byte = static_cast<std::uint8_t>(rng() & 0xffU);
                    }
                    appendBytes(stream, submessage(0x70U + static_cast<std::uint8_t>(rng() % 0x20U),
                                                  little_endian ? 0x01U : 0x00U, body,
                                                  little_endian));
                    break;
                }
            }
        }

        if ((rng() & 3U) == 0) {
            appendBytes(stream, rtpsHeader(static_cast<std::uint8_t>((rng() + 1U) & 0xffU)));
            appendBytes(stream, padSubmessage(true, 0));
        }

        RunResult whole = runChunked(stream, 0);
        CHECK(whole.report.status == FinishStatus::Complete);
        CHECK(whole.report.error_count == 0);

        for (std::size_t choice : chunk_choices) {
            RunResult split = runChunked(stream, choice);
            expectEquivalent(whole, split, "random-fixed-chunk");
        }

        for (unsigned split_index = 0; split_index < 4; ++split_index) {
            const std::size_t random_chunk = 1U + (rng() % std::max<std::size_t>(1U, stream.size()));
            RunResult split = runChunked(stream, random_chunk);
            expectEquivalent(whole, split, "random-chunk-size");
        }
    }
}

}  // namespace

int main() {
    testEmptyAndEmptyFrame();
    testTruncation();
    testInvalidMagicAndRecovery();
    testBadAlignmentRecovery();
    testNestedOutOfRange();
    testComplexChunkEquivalenceAndFields();
    testLargeStreamingPayloadDoesNotBuffer();
    testRandomChunkEquivalence();

    if (g_failures == 0) {
        std::cout << "rtps_stream tests passed\n";
        return 0;
    }
    std::cerr << "rtps_stream tests failed: " << g_failures << " check(s)\n";
    return 1;
}
