#include "nvme_tcp/pdu_decoder.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <utility>
#include <vector>

namespace {

using nvme_tcp::Crc32c;
using nvme_tcp::DataChunk;
using nvme_tcp::Decoder;
using nvme_tcp::DecoderConfig;
using nvme_tcp::EventSink;
using nvme_tcp::FeedResult;
using nvme_tcp::PduInfo;
using nvme_tcp::PduType;
using nvme_tcp::ProtocolError;
using nvme_tcp::TransferStatus;

#define CHECK(condition)                                                     \
    do {                                                                     \
        if (!(condition)) {                                                  \
            std::cerr << "CHECK failed at " << __FILE__ << ':' << __LINE__  \
                      << ": " #condition << '\n';                            \
            std::exit(EXIT_FAILURE);                                         \
        }                                                                    \
    } while (false)

void put_le16(std::vector<std::uint8_t>& bytes, std::size_t offset,
              std::uint16_t value) {
    bytes[offset] = static_cast<std::uint8_t>(value & 0xFFU);
    bytes[offset + 1U] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
}

void put_le32(std::vector<std::uint8_t>& bytes, std::size_t offset,
              std::uint32_t value) {
    bytes[offset] = static_cast<std::uint8_t>(value & 0xFFU);
    bytes[offset + 1U] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
    bytes[offset + 2U] = static_cast<std::uint8_t>((value >> 16U) & 0xFFU);
    bytes[offset + 3U] = static_cast<std::uint8_t>((value >> 24U) & 0xFFU);
}

std::vector<std::uint8_t> make_data_pdu(
    std::uint16_t command_id, std::uint16_t transfer_tag,
    std::uint32_t data_offset, const std::vector<std::uint8_t>& payload,
    bool header_digest, bool data_digest, bool last = false,
    bool success = false, std::size_t padding = 0U,
    std::uint8_t extra_flags = 0U, PduType type = PduType::H2cData) {
    constexpr std::size_t header_length = nvme_tcp::kDataPduHeaderSize;
    const std::size_t header_end =
        header_length + (header_digest ? nvme_tcp::kDigestSize : 0U);
    std::size_t pdo = header_end + padding;
    pdo = ((pdo + 3U) / 4U) * 4U;
    CHECK(pdo <= 255U);

    const std::size_t digest_tail =
        data_digest ? nvme_tcp::kDigestSize : 0U;
    const std::size_t plen = pdo + payload.size() + digest_tail;
    CHECK(plen <= static_cast<std::size_t>(
                      std::numeric_limits<std::uint32_t>::max()));

    std::vector<std::uint8_t> pdu(plen, 0U);
    pdu[0] = static_cast<std::uint8_t>(type);
    std::uint8_t flags = extra_flags;
    if (header_digest) {
        flags = static_cast<std::uint8_t>(flags | nvme_tcp::kFlagHdgst);
    }
    if (data_digest) {
        flags = static_cast<std::uint8_t>(flags | nvme_tcp::kFlagDdgst);
    }
    if (last) {
        flags = static_cast<std::uint8_t>(flags | nvme_tcp::kFlagLast);
    }
    if (success) {
        flags = static_cast<std::uint8_t>(flags | nvme_tcp::kFlagSuccess);
    }
    pdu[1] = flags;
    pdu[2] = static_cast<std::uint8_t>(header_length);
    pdu[3] = static_cast<std::uint8_t>(pdo);
    put_le32(pdu, 4U, static_cast<std::uint32_t>(plen));

    put_le16(pdu, 8U, command_id);
    put_le16(pdu, 10U, transfer_tag);
    put_le32(pdu, 12U, data_offset);
    put_le32(pdu, 16U, static_cast<std::uint32_t>(payload.size()));

    if (padding != 0U) {
        std::fill(pdu.begin() + static_cast<std::ptrdiff_t>(header_end),
                  pdu.begin() + static_cast<std::ptrdiff_t>(pdo), 0xA5U);
    }
    if (!payload.empty()) {
        std::copy(payload.begin(), payload.end(),
                  pdu.begin() + static_cast<std::ptrdiff_t>(pdo));
    }
    if (header_digest) {
        put_le32(pdu, header_length,
                 nvme_tcp::crc32c(pdu.data(), header_length));
    }
    if (data_digest) {
        put_le32(pdu, pdo + payload.size(),
                 nvme_tcp::crc32c(payload.data(), payload.size()));
    }
    return pdu;
}

std::vector<std::uint8_t> make_r2t_pdu(std::uint16_t command_id,
                                       std::uint16_t transfer_tag,
                                       std::uint32_t r2t_offset,
                                       std::uint32_t r2t_length,
                                       bool header_digest = false,
                                       std::uint8_t extra_flags = 0U) {
    constexpr std::size_t header_length = nvme_tcp::kR2tPduHeaderSize;
    const std::size_t plen =
        header_length + (header_digest ? nvme_tcp::kDigestSize : 0U);
    std::vector<std::uint8_t> pdu(plen, 0U);
    pdu[0] = static_cast<std::uint8_t>(PduType::R2t);
    pdu[1] = static_cast<std::uint8_t>(
        extra_flags | (header_digest ? nvme_tcp::kFlagHdgst : 0U));
    pdu[2] = static_cast<std::uint8_t>(header_length);
    pdu[3] = 0U;
    put_le32(pdu, 4U, static_cast<std::uint32_t>(plen));
    put_le16(pdu, 8U, command_id);
    put_le16(pdu, 10U, transfer_tag);
    put_le32(pdu, 12U, r2t_offset);
    put_le32(pdu, 16U, r2t_length);
    if (header_digest) {
        put_le32(pdu, header_length,
                 nvme_tcp::crc32c(pdu.data(), header_length));
    }
    return pdu;
}

std::vector<std::uint8_t> make_common_header(PduType type, std::uint8_t flags,
                                             std::uint8_t hlen,
                                             std::uint8_t pdo,
                                             std::uint32_t plen) {
    std::vector<std::uint8_t> header(nvme_tcp::kCommonHeaderSize, 0U);
    header[0] = static_cast<std::uint8_t>(type);
    header[1] = flags;
    header[2] = hlen;
    header[3] = pdo;
    put_le32(header, 4U, plen);
    return header;
}

void append(std::vector<std::uint8_t>& destination,
            const std::vector<std::uint8_t>& source) {
    destination.insert(destination.end(), source.begin(), source.end());
}

class RecordingSink final : public EventSink {
public:
    struct RecordedChunk {
        std::uint16_t command_id = 0U;
        std::uint32_t offset = 0U;
        std::vector<std::uint8_t> bytes;
        bool last = false;
    };

    explicit RecordingSink(std::size_t storage_size = 256U,
                           std::uint8_t fill = 0xCCU)
        : memory(storage_size, fill) {}

    void on_pdu(const PduInfo& info) override { pdus.push_back(info); }

    void on_data(const DataChunk& chunk) override {
        CHECK(chunk.data != nullptr || chunk.length == 0U);
        CHECK(static_cast<std::size_t>(chunk.data_offset) + chunk.length <=
              memory.size());

        RecordedChunk recorded;
        recorded.command_id = chunk.command_id;
        recorded.offset = chunk.data_offset;
        recorded.last = chunk.last;
        if (chunk.length != 0U) {
            recorded.bytes.assign(chunk.data, chunk.data + chunk.length);
            std::copy(chunk.data, chunk.data + chunk.length,
                      memory.begin() +
                          static_cast<std::ptrdiff_t>(chunk.data_offset));
        }
        chunks.push_back(std::move(recorded));
    }

    void on_transfer_complete(const TransferStatus& status) override {
        completions.push_back(status);
    }

    void on_fatal(const FeedResult& result) override {
        fatal_events.push_back(result);
    }

    std::vector<PduInfo> pdus;
    std::vector<RecordedChunk> chunks;
    std::vector<TransferStatus> completions;
    std::vector<FeedResult> fatal_events;
    std::vector<std::uint8_t> memory;
};

std::vector<std::uint8_t> make_pattern(std::uint8_t first,
                                       std::size_t length) {
    std::vector<std::uint8_t> bytes(length);
    for (std::size_t index = 0U; index < bytes.size(); ++index) {
        bytes[index] =
            static_cast<std::uint8_t>(first + static_cast<std::uint8_t>(index));
    }
    return bytes;
}

void test_crc32c_vectors_and_incremental_updates() {
    const char* check = "123456789";
    CHECK(nvme_tcp::crc32c(check, 9U) == 0xE3069283U);

    Crc32c crc;
    crc.update(check, 4U);
    crc.update(check + 4, 5U);
    CHECK(crc.value() == 0xE3069283U);

    crc.reset();
    crc.update(check, 9U);
    CHECK(crc.value() == 0xE3069283U);
    CHECK(Crc32c::compute(check, 9U) == 0xE3069283U);
}

void test_single_byte_fragmentation_with_digests() {
    RecordingSink sink(64U);
    Decoder decoder(DecoderConfig{}, &sink);
    CHECK(decoder.begin_transfer(0x1234U, 12U));

    std::vector<std::uint8_t> wire;
    append(wire, make_r2t_pdu(0x1234U, 0x55U, 0U, 12U, true));
    append(wire, make_data_pdu(0x1234U, 0x55U, 0U, make_pattern(0x10U, 6U),
                               true, true));
    append(wire, make_data_pdu(0x1234U, 0x55U, 6U, make_pattern(0x20U, 6U),
                               true, true, true));

    for (std::size_t index = 0U; index < wire.size(); ++index) {
        const FeedResult result = decoder.feed(wire.data() + index, 1U);
        if (!result.ok()) {
            std::cerr << "single-byte feed failed at byte " << index << ": "
                      << nvme_tcp::to_string(result.error) << '\n';
        }
        CHECK(result.ok());
        CHECK(result.consumed == 1U);
    }

    CHECK(!decoder.is_fatal());
    CHECK(sink.pdus.size() == 3U);
    CHECK(sink.chunks.size() == 2U);
    CHECK(sink.chunks[0].offset == 0U);
    CHECK(sink.chunks[1].offset == 6U);
    CHECK(sink.chunks[1].bytes == make_pattern(0x20U, 6U));
    CHECK(sink.completions.size() == 1U);
    CHECK(sink.completions[0].received_bytes == 12U);
    CHECK(sink.completions[0].complete);
    CHECK(sink.memory[0] == 0x10U);
    CHECK(sink.memory[5] == 0x15U);
    CHECK(sink.memory[6] == 0x20U);
    CHECK(sink.memory[11] == 0x25U);
}

void test_multiple_pdus_in_one_feed_and_out_of_order_data() {
    RecordingSink sink(32U);
    Decoder decoder(DecoderConfig{}, &sink);
    CHECK(decoder.begin_transfer(0x0007U, 16U));

    std::vector<std::uint8_t> wire;
    append(wire, make_r2t_pdu(0x0007U, 0x11U, 0U, 16U));
    append(wire, make_data_pdu(0x0007U, 0x11U, 8U, make_pattern(0x80U, 8U),
                               true, true));
    append(wire, make_data_pdu(0x0007U, 0x11U, 0U, make_pattern(0x40U, 8U),
                               true, true, true));

    const FeedResult result = decoder.feed(wire);
    CHECK(result.ok());
    CHECK(result.consumed == wire.size());
    CHECK(result.pdus_completed == 3U);
    CHECK(result.data_bytes_committed == 16U);
    CHECK(sink.chunks.size() == 2U);
    CHECK(sink.chunks[0].offset == 8U);
    CHECK(sink.chunks[1].offset == 0U);
    CHECK(sink.completions.size() == 1U);
    for (std::size_t index = 0U; index < 8U; ++index) {
        CHECK(sink.memory[index] ==
              static_cast<std::uint8_t>(0x40U + static_cast<std::uint8_t>(index)));
        CHECK(sink.memory[index + 8U] ==
              static_cast<std::uint8_t>(0x80U + static_cast<std::uint8_t>(index)));
    }
}

void test_reserved_bits_enter_fatal_and_reject_more_input() {
    RecordingSink sink(16U);
    Decoder decoder(DecoderConfig{}, &sink);
    CHECK(decoder.begin_transfer(0x0101U, 4U));

    const auto bad = make_data_pdu(0x0101U, 1U, 0U, make_pattern(0U, 4U),
                                   false, false, false, false, 0U, 0x80U);
    const FeedResult first = decoder.feed(bad);
    CHECK(!first.ok());
    CHECK(first.fatal);
    CHECK(first.error == ProtocolError::ReservedBitsSet);
    CHECK(decoder.is_fatal());
    CHECK(decoder.fatal_error() == ProtocolError::ReservedBitsSet);
    CHECK(decoder.buffered_bytes() == 0U);
    CHECK(sink.fatal_events.size() == 1U);
    CHECK(sink.chunks.empty());

    const std::vector<std::uint8_t> memory_before = sink.memory;
    const auto valid = make_data_pdu(0x0101U, 1U, 0U, make_pattern(0U, 4U),
                                     false, false, true);
    const FeedResult second = decoder.feed(valid);
    CHECK(!second.ok());
    CHECK(second.fatal);
    CHECK(second.error == ProtocolError::ReservedBitsSet);
    CHECK(second.consumed == 0U);
    CHECK(second.pdus_completed == 0U);
    CHECK(second.data_bytes_committed == 0U);
    CHECK(sink.fatal_events.size() == 1U);
    CHECK(sink.chunks.empty());
    CHECK(sink.memory == memory_before);
}

void test_pdo_padding_is_not_digested_as_data() {
    RecordingSink sink(16U);
    Decoder decoder(DecoderConfig{}, &sink);
    CHECK(decoder.begin_transfer(0x2020U, 4U));

    const std::vector<std::uint8_t> payload{0xDEU, 0xADU, 0xBEU, 0xEFU};
    const auto pdu = make_data_pdu(0x2020U, 0x22U, 0U, payload, true, true,
                                   true, false, 8U);
    CHECK(pdu[3] == 36U);
    CHECK(pdu[28] == 0xA5U);
    CHECK(pdu[35] == 0xA5U);

    for (std::size_t index = 0U; index < pdu.size(); ++index) {
        CHECK(decoder.feed(pdu.data() + index, 1U).ok());
    }
    CHECK(sink.chunks.size() == 1U);
    CHECK(sink.chunks[0].bytes == payload);
    CHECK(sink.completions.size() == 1U);
    CHECK(sink.memory[0] == 0xDEU);
    CHECK(sink.memory[3] == 0xEFU);
}

void test_header_digest_flip_is_fatal() {
    RecordingSink sink(16U);
    Decoder decoder(DecoderConfig{}, &sink);
    CHECK(decoder.begin_transfer(0x3030U, 4U));

    auto pdu = make_data_pdu(0x3030U, 0x33U, 0U, make_pattern(0x30U, 4U),
                             true, true, true);
    pdu[9] = static_cast<std::uint8_t>(pdu[9] ^ 0x01U);
    const FeedResult result = decoder.feed(pdu);
    CHECK(result.error == ProtocolError::HeaderDigestMismatch);
    CHECK(result.fatal);
    CHECK(decoder.is_fatal());
    CHECK(sink.chunks.empty());
    CHECK(sink.memory[0] == 0xCCU);
    CHECK(nvme_tcp::fatal_error_status(result.error) ==
          nvme_tcp::FatalErrorStatus::HeaderDigestError);
}

void test_data_digest_flip_does_not_commit_sg_data() {
    RecordingSink sink(16U);
    Decoder decoder(DecoderConfig{}, &sink);
    CHECK(decoder.begin_transfer(0x4040U, 8U));
    CHECK(decoder.feed(make_data_pdu(0x4040U, 0x44U, 0U,
                                     make_pattern(0x50U, 4U), false, false,
                                     false))
              .ok());
    CHECK(sink.chunks.size() == 1U);
    const std::vector<std::uint8_t> committed_before = sink.memory;

    auto pdu = make_data_pdu(0x4040U, 0x44U, 4U, make_pattern(0x60U, 4U),
                             true, true, true);
    const std::size_t pdo = pdu[3];
    pdu[pdo] = static_cast<std::uint8_t>(pdu[pdo] ^ 0x01U);
    const FeedResult result = decoder.feed(pdu);
    CHECK(result.error == ProtocolError::DataDigestMismatch);
    CHECK(result.fatal);
    CHECK(decoder.is_fatal());
    CHECK(sink.pdus.size() == 1U);
    CHECK(sink.chunks.size() == 1U);
    CHECK(sink.completions.empty());
    CHECK(sink.memory == committed_before);
    CHECK(nvme_tcp::fatal_error_status(result.error) ==
          nvme_tcp::FatalErrorStatus::NoFatalStatus);
}

void expect_immediate_error(const std::vector<std::uint8_t>& header,
                            ProtocolError expected) {
    RecordingSink sink(16U);
    Decoder decoder(DecoderConfig{}, &sink);
    CHECK(decoder.begin_transfer(1U, 64U));
    const FeedResult result = decoder.feed(header);
    CHECK(result.error == expected);
    CHECK(result.fatal);
    CHECK(result.consumed == header.size());
    CHECK(decoder.is_fatal());
    CHECK(sink.chunks.empty());
}

void test_malformed_headers_fail_immediately() {
    expect_immediate_error(
        make_common_header(PduType::H2cData, 0U, 4U, 0U, 8U),
        ProtocolError::InvalidHeaderLength);
    expect_immediate_error(
        make_common_header(PduType::H2cData, 0U, 24U, 0U, 8U),
        ProtocolError::PduLengthBelowHeader);
    expect_immediate_error(
        make_common_header(PduType::H2cData, 0U, 24U, 2U, 40U),
        ProtocolError::PdoMisaligned);
    expect_immediate_error(
        make_common_header(PduType::H2cData, 0U, 24U, 16U, 40U),
        ProtocolError::PdoBeforeHeader);
    expect_immediate_error(
        make_common_header(PduType::H2cData, nvme_tcp::kFlagHdgst, 24U, 24U,
                           40U),
        ProtocolError::PdoBeforeHeader);
    expect_immediate_error(
        make_common_header(PduType::H2cData, nvme_tcp::kFlagDdgst, 24U, 28U,
                           30U),
        ProtocolError::PayloadLengthOutOfBounds);
    expect_immediate_error(
        make_common_header(PduType::H2cData, nvme_tcp::kFlagHdgst, 24U, 0U,
                           24U),
        ProtocolError::InvalidPduLength);
    expect_immediate_error(
        make_common_header(static_cast<PduType>(0x08U), 0U, 24U, 0U, 24U),
        ProtocolError::InvalidPduType);
}

void test_data_length_field_mismatch_and_limits() {
    RecordingSink sink(16U);
    Decoder decoder(DecoderConfig{}, &sink);
    CHECK(decoder.begin_transfer(0x5050U, 16U));
    auto pdu = make_data_pdu(0x5050U, 0x55U, 0U, make_pattern(0U, 4U),
                             false, false, false);
    put_le32(pdu, 16U, 5U);
    const FeedResult result = decoder.feed(pdu);
    CHECK(result.error == ProtocolError::PayloadLengthOutOfBounds);
    CHECK(result.fatal);
    CHECK(sink.chunks.empty());

    DecoderConfig limited;
    limited.max_data_length = 4U;
    RecordingSink limited_sink(16U);
    Decoder limited_decoder(limited, &limited_sink);
    CHECK(limited_decoder.begin_transfer(0x5051U, 8U));
    const auto oversized = make_common_header(
        PduType::H2cData, 0U, 24U, 24U, 32U);
    const FeedResult limited_result = limited_decoder.feed(oversized);
    CHECK(limited_result.error == ProtocolError::DataLengthLimitExceeded);
    CHECK(limited_result.fatal);
}

void test_reserved_header_bytes_are_rejected() {
    RecordingSink sink(16U);
    Decoder decoder(DecoderConfig{}, &sink);
    CHECK(decoder.begin_transfer(0x6060U, 4U));
    auto pdu = make_data_pdu(0x6060U, 0x66U, 0U, make_pattern(0U, 4U),
                             false, false, true);
    pdu[20] = 1U;
    const FeedResult result = decoder.feed(pdu);
    CHECK(result.error == ProtocolError::ReservedFieldNonZero);
    CHECK(result.fatal);
    CHECK(sink.chunks.empty());
}

void test_data_overlap_does_not_modify_committed_memory() {
    RecordingSink sink(24U);
    Decoder decoder(DecoderConfig{}, &sink);
    CHECK(decoder.begin_transfer(0x7070U, 16U));

    const auto first = make_data_pdu(0x7070U, 0x77U, 0U, make_pattern(0xA0U, 8U),
                                     false, false, false);
    CHECK(decoder.feed(first).ok());
    CHECK(sink.chunks.size() == 1U);

    TransferStatus status;
    CHECK(decoder.transfer_status(0x7070U, status));
    CHECK(status.received_bytes == 8U);
    CHECK(!status.complete);

    const auto overlapping =
        make_data_pdu(0x7070U, 0x77U, 4U, make_pattern(0xB0U, 8U), false,
                      false, true);
    const FeedResult result = decoder.feed(overlapping);
    CHECK(result.error == ProtocolError::OverlappingData);
    CHECK(result.fatal);
    CHECK(sink.chunks.size() == 1U);
    CHECK(sink.completions.empty());
    for (std::size_t index = 0U; index < 8U; ++index) {
        CHECK(sink.memory[index] ==
              static_cast<std::uint8_t>(0xA0U + static_cast<std::uint8_t>(index)));
    }
    for (std::size_t index = 8U; index < 16U; ++index) {
        CHECK(sink.memory[index] == 0xCCU);
    }
}

void test_exact_transfer_length_is_required() {
    RecordingSink sink(24U);
    Decoder decoder(DecoderConfig{}, &sink);
    CHECK(decoder.begin_transfer(0x8080U, 8U));
    CHECK(decoder.feed(make_data_pdu(0x8080U, 0x88U, 0U,
                                     make_pattern(0x10U, 4U), false, false,
                                     false))
              .ok());
    CHECK(sink.completions.empty());
    CHECK(decoder.feed(make_data_pdu(0x8080U, 0x88U, 4U,
                                     make_pattern(0x20U, 4U), false, false,
                                     true))
              .ok());
    CHECK(sink.completions.size() == 1U);
    CHECK(sink.completions[0].received_bytes == 8U);

    RecordingSink bad_sink(24U);
    Decoder bad_decoder(DecoderConfig{}, &bad_sink);
    CHECK(bad_decoder.begin_transfer(0x8081U, 8U));
    CHECK(bad_decoder.feed(make_data_pdu(0x8081U, 1U, 0U,
                                         make_pattern(0x10U, 4U), false,
                                         false, false))
              .ok());
    const FeedResult result = bad_decoder.feed(
        make_data_pdu(0x8081U, 1U, 8U, make_pattern(0x20U, 4U), false, false,
                      true));
    CHECK(result.error == ProtocolError::DataOutOfRange);
    CHECK(result.fatal);
    CHECK(bad_sink.chunks.size() == 1U);
    CHECK(bad_sink.completions.empty());
}

void test_r2t_sequence_is_monotonic_and_bounds_checked() {
    RecordingSink sink(32U);
    Decoder decoder(DecoderConfig{}, &sink);
    CHECK(decoder.begin_transfer(0x9090U, 16U));
    CHECK(decoder.feed(make_r2t_pdu(0x9090U, 1U, 0U, 8U)).ok());
    CHECK(decoder.feed(make_r2t_pdu(0x9090U, 1U, 8U, 8U)).ok());
    const FeedResult overlap = decoder.feed(make_r2t_pdu(0x9090U, 1U, 4U, 8U));
    CHECK(overlap.error == ProtocolError::R2tSequenceError);
    CHECK(overlap.fatal);

    RecordingSink range_sink(32U);
    Decoder range_decoder(DecoderConfig{}, &range_sink);
    CHECK(range_decoder.begin_transfer(0x9091U, 16U));
    CHECK(range_decoder.feed(make_r2t_pdu(0x9091U, 1U, 0U, 8U)).ok());
    const FeedResult outside = range_decoder.feed(
        make_data_pdu(0x9091U, 1U, 8U, make_pattern(0U, 8U), false, false,
                      true));
    CHECK(outside.error == ProtocolError::DataOutOfRange);
    CHECK(outside.fatal);
    CHECK(range_sink.chunks.empty());

    RecordingSink r2t_bounds_sink(32U);
    Decoder r2t_bounds_decoder(DecoderConfig{}, &r2t_bounds_sink);
    CHECK(r2t_bounds_decoder.begin_transfer(0x9092U, 8U));
    const FeedResult r2t_bounds =
        r2t_bounds_decoder.feed(make_r2t_pdu(0x9092U, 1U, 4U, 8U));
    CHECK(r2t_bounds.error == ProtocolError::DataOutOfRange);
    CHECK(r2t_bounds.fatal);
}

void test_c2h_data_success_bit() {
    RecordingSink sink(16U);
    Decoder decoder(DecoderConfig{}, &sink);
    CHECK(decoder.begin_transfer(0xA0A0U, 4U));
    const std::vector<std::uint8_t> payload{1U, 2U, 3U, 4U};
    const auto pdu = make_data_pdu(0xA0A0U, 0xA1U, 0U, payload, true, true,
                                   true, true, 0U, 0U, PduType::C2hData);
    const FeedResult result = decoder.feed(pdu);
    CHECK(result.ok());
    CHECK(sink.pdus.size() == 1U);
    CHECK(sink.pdus[0].type == PduType::C2hData);
    CHECK((sink.pdus[0].flags & nvme_tcp::kFlagSuccess) != 0U);
    CHECK(sink.chunks.size() == 1U);
    CHECK(sink.chunks[0].last);
    CHECK(sink.chunks[0].bytes == payload);
    CHECK(sink.completions.size() == 1U);
}

void test_zero_length_data_digest() {
    RecordingSink sink(8U);
    Decoder decoder(DecoderConfig{}, &sink);
    std::vector<std::uint8_t> pdu =
        make_common_header(PduType::CapsuleCmd, nvme_tcp::kFlagDdgst, 8U, 0U,
                           12U);
    pdu.resize(12U, 0U);
    put_le32(pdu, 8U, nvme_tcp::crc32c(nullptr, 0U));

    const FeedResult result = decoder.feed(pdu);
    CHECK(result.ok());
    CHECK(sink.pdus.size() == 1U);
    CHECK(sink.pdus[0].has_data_digest);
    CHECK(sink.pdus[0].payload_length == 0U);
    CHECK(sink.chunks.empty());
}

} // namespace

int main() {
    test_crc32c_vectors_and_incremental_updates();
    test_single_byte_fragmentation_with_digests();
    test_multiple_pdus_in_one_feed_and_out_of_order_data();
    test_reserved_bits_enter_fatal_and_reject_more_input();
    test_pdo_padding_is_not_digested_as_data();
    test_header_digest_flip_is_fatal();
    test_data_digest_flip_does_not_commit_sg_data();
    test_malformed_headers_fail_immediately();
    test_data_length_field_mismatch_and_limits();
    test_reserved_header_bytes_are_rejected();
    test_data_overlap_does_not_modify_committed_memory();
    test_exact_transfer_length_is_required();
    test_r2t_sequence_is_monotonic_and_bounds_checked();
    test_c2h_data_success_bit();
    test_zero_length_data_digest();
    std::cout << "all nvme_tcp pdu decoder tests passed\n";
    return EXIT_SUCCESS;
}
