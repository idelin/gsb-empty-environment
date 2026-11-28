#include "sctp/sctp_core.hpp"

#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const char* expression, int line) {
    if (!condition) {
        std::cerr << "FAIL line " << line << ": " << expression << '\n';
        ++failures;
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

std::vector<std::uint8_t> bytes(const std::string& text) {
    return std::vector<std::uint8_t>(text.begin(), text.end());
}

sctp::DataChunk make_chunk(sctp::Tsn tsn, std::uint16_t stream_id,
                           sctp::Ssn ssn, const std::string& text,
                           bool unordered, bool begin, bool end) {
    sctp::DataChunk chunk;
    chunk.tsn = tsn;
    chunk.stream_id = stream_id;
    chunk.ssn = ssn;
    chunk.ppid = 0x11223344U;
    chunk.unordered = unordered;
    chunk.begin = begin;
    chunk.end = end;
    chunk.payload = bytes(text);
    return chunk;
}

sctp::DataChunk complete(sctp::Tsn tsn, std::uint16_t stream_id,
                         sctp::Ssn ssn, const std::string& text,
                         bool unordered = false) {
    return make_chunk(tsn, stream_id, ssn, text, unordered, true, true);
}

void test_serial_arithmetic() {
    CHECK(sctp::tsn_lt(0xFFFFFFFFU, 0U));
    CHECK(!sctp::tsn_lt(0U, 0xFFFFFFFFU));
    CHECK(sctp::tsn_gt(0U, 0xFFFFFFFFU));
    CHECK(sctp::tsn_lt(0x7FFFFFFEU, 0x7FFFFFFFU));
    CHECK(!sctp::tsn_lt(0x80000000U, 0U));
    CHECK(!sctp::tsn_lt(0U, 0x80000000U));
    CHECK(!sctp::tsn_lt(10U, 10U));
    CHECK(sctp::tsn_le(10U, 10U));
    CHECK(sctp::tsn_distance(0xFFFFFFFFU, 2U) == 3U);

    CHECK(sctp::ssn_lt(0xFFFFU, 0U));
    CHECK(sctp::ssn_gt(0U, 0xFFFFU));
    CHECK(!sctp::ssn_lt(0x8000U, 0U));
    CHECK(sctp::ssn_distance(0xFFFEU, 1U) == 3U);
}

void test_sack_gaps_and_duplicates() {
    sctp::ReceiverConfig config;
    config.initial_tsn = 1000U;
    config.receive_window_bytes = 100U;
    sctp::Receiver receiver(config);

    auto result = receiver.receive(complete(1000U, 0U, 0U, "a"));
    CHECK(result.accepted);
    CHECK(result.delivered.size() == 1U);
    CHECK(receiver.cumulative_tsn_ack() == 1000U);

    result = receiver.receive(complete(1002U, 1U, 0U, "b", true));
    CHECK(result.delivered.size() == 1U);
    result = receiver.receive(complete(1003U, 2U, 0U, "c", true));
    CHECK(result.delivered.size() == 1U);
    result = receiver.receive(complete(1005U, 3U, 0U, "d", true));
    CHECK(result.delivered.size() == 1U);

    result = receiver.receive(complete(1002U, 1U, 0U, "b", true));
    CHECK(result.duplicate);
    CHECK(!result.accepted);

    sctp::SackChunk sack = receiver.make_sack();
    CHECK(sack.cumulative_tsn_ack == 1000U);
    CHECK(sack.a_rwnd == 100U);
    CHECK(sack.gap_ack_blocks.size() == 2U);
    CHECK(sack.gap_ack_blocks[0] == (sctp::GapAckBlock{2U, 3U}));
    CHECK(sack.gap_ack_blocks[1] == (sctp::GapAckBlock{5U, 5U}));
    CHECK(sack.duplicate_tsns.size() == 1U);
    CHECK(sack.duplicate_tsns[0] == 1002U);

    sack = receiver.generate_sack();
    CHECK(sack.duplicate_tsns.size() == 1U);
    CHECK(receiver.make_sack().duplicate_tsns.empty());

    result = receiver.receive(complete(1001U, 4U, 0U, "e", true));
    CHECK(result.delivered.size() == 1U);
    CHECK(receiver.cumulative_tsn_ack() == 1003U);
    sack = receiver.make_sack();
    CHECK(sack.gap_ack_blocks.size() == 1U);
    CHECK(sack.gap_ack_blocks[0] == (sctp::GapAckBlock{2U, 2U}));
    CHECK(receiver.buffered_bytes() == 0U);
    CHECK(receiver.a_rwnd() == 100U);

    result = receiver.receive(complete(1004U, 5U, 0U, "f", true));
    CHECK(result.delivered.size() == 1U);
    CHECK(receiver.cumulative_tsn_ack() == 1005U);
    CHECK(receiver.make_sack().gap_ack_blocks.empty());
}

void test_multistream_no_head_of_line_block() {
    sctp::ReceiverConfig config;
    config.receive_window_bytes = 64U;
    sctp::Receiver receiver(config);

    auto result = receiver.receive(complete(1U, 0U, 1U, "stream0-second"));
    CHECK(result.delivered.empty());
    CHECK(receiver.buffered_bytes() == 14U);
    CHECK(receiver.a_rwnd() == 50U);
    CHECK(receiver.next_ssn(0U) == 0U);

    result = receiver.receive(complete(2U, 1U, 0U, "stream1-first"));
    CHECK(result.delivered.size() == 1U);
    CHECK(result.delivered[0].stream_id == 1U);
    CHECK(result.delivered[0].payload == bytes("stream1-first"));
    CHECK(receiver.next_ssn(1U) == 1U);

    result = receiver.receive(complete(0U, 0U, 0U, "stream0-first"));
    CHECK(result.delivered.size() == 2U);
    CHECK(result.delivered[0].stream_id == 0U);
    CHECK(result.delivered[0].ssn == 0U);
    CHECK(result.delivered[1].stream_id == 0U);
    CHECK(result.delivered[1].ssn == 1U);
    CHECK(receiver.next_ssn(0U) == 2U);
    CHECK(receiver.buffered_bytes() == 0U);
    CHECK(receiver.cumulative_tsn_ack() == 2U);
}

void test_fragmented_reassembly_out_of_order() {
    sctp::ReceiverConfig config;
    config.initial_tsn = 10U;
    sctp::Receiver receiver(config);

    auto result = receiver.receive(
        make_chunk(11U, 2U, 0U, "cd", false, false, false));
    CHECK(result.accepted);
    CHECK(result.delivered.empty());
    result = receiver.receive(
        make_chunk(12U, 2U, 0U, "ef", false, false, true));
    CHECK(result.delivered.empty());

    result = receiver.receive(
        make_chunk(10U, 2U, 0U, "ab", false, true, false));
    CHECK(result.delivered.size() == 1U);
    CHECK(result.delivered[0].payload == bytes("abcdef"));
    CHECK(result.delivered[0].stream_id == 2U);
    CHECK(receiver.cumulative_tsn_ack() == 12U);
    CHECK(receiver.next_ssn(2U) == 1U);

    result = receiver.receive(
        make_chunk(15U, 3U, 0U, "34", true, false, true));
    CHECK(result.delivered.empty());
    result = receiver.receive(
        make_chunk(14U, 3U, 0U, "12", true, true, false));
    CHECK(result.delivered.size() == 1U);
    CHECK(result.delivered[0].payload == bytes("1234"));
    CHECK(result.delivered[0].unordered);
    CHECK(receiver.cumulative_tsn_ack() == 12U);
    sctp::SackChunk sack = receiver.make_sack();
    CHECK(sack.gap_ack_blocks.size() == 1U);
    CHECK(sack.gap_ack_blocks[0] == (sctp::GapAckBlock{2U, 3U}));
}

void test_ssn_wraparound() {
    sctp::ReceiverConfig config;
    config.initial_tsn = 100U;
    sctp::Receiver receiver(config);
    receiver.set_next_ssn(0U, 0xFFFEU);

    auto result = receiver.receive(complete(100U, 0U, 0xFFFEU, "A"));
    CHECK(result.delivered.size() == 1U);
    CHECK(result.delivered[0].payload == bytes("A"));
    CHECK(receiver.next_ssn(0U) == 0xFFFFU);

    result = receiver.receive(complete(101U, 0U, 0U, "C"));
    CHECK(result.delivered.empty());
    CHECK(receiver.buffered_bytes() == 1U);

    result = receiver.receive(complete(102U, 0U, 0xFFFFU, "B"));
    CHECK(result.delivered.size() == 2U);
    CHECK(result.delivered[0].payload == bytes("B"));
    CHECK(result.delivered[1].payload == bytes("C"));
    CHECK(receiver.next_ssn(0U) == 1U);
    CHECK(receiver.buffered_bytes() == 0U);
}

void test_tsn_wraparound() {
    sctp::ReceiverConfig config;
    config.initial_tsn = 0xFFFFFFFFU;
    sctp::Receiver receiver(config);

    auto result = receiver.receive(
        complete(0xFFFFFFFFU, 0U, 0U, "last", true));
    CHECK(result.delivered.size() == 1U);
    CHECK(receiver.cumulative_tsn_ack() == 0xFFFFFFFFU);

    result = receiver.receive(complete(0U, 1U, 0U, "zero", true));
    CHECK(result.delivered.size() == 1U);
    CHECK(receiver.cumulative_tsn_ack() == 0U);

    result = receiver.receive(complete(1U, 2U, 0U, "one", true));
    CHECK(result.delivered.size() == 1U);
    CHECK(receiver.cumulative_tsn_ack() == 1U);

    sctp::Receiver gap_receiver(0xFFFFFFFEU);
    result = gap_receiver.receive(
        complete(0xFFFFFFFEU, 0U, 0U, "first", true));
    CHECK(result.delivered.size() == 1U);
    result = gap_receiver.receive(complete(0U, 1U, 0U, "wrapped", true));
    CHECK(result.delivered.size() == 1U);
    sctp::SackChunk sack = gap_receiver.make_sack();
    CHECK(sack.cumulative_tsn_ack == 0xFFFFFFFEU);
    CHECK(sack.gap_ack_blocks.size() == 1U);
    CHECK(sack.gap_ack_blocks[0] == (sctp::GapAckBlock{2U, 2U}));
    result = gap_receiver.receive(
        complete(0xFFFFFFFFU, 2U, 0U, "middle", true));
    CHECK(result.delivered.size() == 1U);
    CHECK(gap_receiver.cumulative_tsn_ack() == 0U);
}

void test_forward_tsn_receiver_cleanup() {
    sctp::ReceiverConfig config;
    config.initial_tsn = 100U;
    config.receive_window_bytes = 64U;
    sctp::Receiver receiver(config);

    auto result = receiver.receive(
        make_chunk(100U, 0U, 0U, "ab", false, true, false));
    CHECK(result.accepted);
    result = receiver.receive(
        make_chunk(101U, 0U, 0U, "cd", false, false, false));
    CHECK(result.accepted);
    result = receiver.receive(complete(103U, 0U, 1U, "later"));
    CHECK(result.delivered.empty());
    CHECK(receiver.buffered_bytes() == 9U);
    CHECK(receiver.out_of_order_chunks() == 1U);

    sctp::ForwardTsnChunk forward;
    forward.new_cumulative_tsn = 102U;
    forward.skipped_streams.push_back(sctp::SkippedStream{0U, 0U});
    result = receiver.receive_forward_tsn(forward);
    CHECK(result.accepted);
    CHECK(result.delivered.size() == 1U);
    CHECK(result.delivered[0].ssn == 1U);
    CHECK(result.delivered[0].payload == bytes("later"));
    CHECK(receiver.cumulative_tsn_ack() == 103U);
    CHECK(receiver.next_ssn(0U) == 2U);
    CHECK(receiver.buffered_bytes() == 0U);
    CHECK(receiver.a_rwnd() == 64U);

    result = receiver.receive(
        make_chunk(110U, 1U, 0U, "xy", false, true, false));
    CHECK(result.accepted);
    CHECK(receiver.buffered_bytes() == 2U);
    sctp::ForwardTsnChunk high_forward;
    high_forward.new_cumulative_tsn = 105U;
    high_forward.skipped_streams.push_back(sctp::SkippedStream{1U, 0U});
    result = receiver.receive_forward_tsn(high_forward);
    CHECK(result.accepted);
    CHECK(receiver.buffered_bytes() == 0U);
    CHECK(receiver.next_ssn(1U) == 1U);

    result = receiver.receive(complete(112U, 1U, 1U, "next"));
    CHECK(result.delivered.size() == 1U);
    CHECK(result.delivered[0].payload == bytes("next"));
}

void test_wire_codecs() {
    sctp::SackChunk sack;
    sack.cumulative_tsn_ack = 0xFFFFFFFFU;
    sack.a_rwnd = 0x11223344U;
    sack.gap_ack_blocks.push_back(sctp::GapAckBlock{1U, 2U});
    sack.gap_ack_blocks.push_back(sctp::GapAckBlock{5U, 5U});
    sack.duplicate_tsns.push_back(0xDEADBEEFU);
    sack.duplicate_tsns.push_back(0x01020304U);

    const std::vector<std::uint8_t> encoded = sctp::encode_sack(sack);
    const std::vector<std::uint8_t> expected = {
        0x03U, 0x00U, 0x00U, 0x20U,
        0xFFU, 0xFFU, 0xFFU, 0xFFU,
        0x11U, 0x22U, 0x33U, 0x44U,
        0x00U, 0x02U, 0x00U, 0x02U,
        0x00U, 0x01U, 0x00U, 0x02U,
        0x00U, 0x05U, 0x00U, 0x05U,
        0xDEU, 0xADU, 0xBEU, 0xEFU,
        0x01U, 0x02U, 0x03U, 0x04U,
    };
    CHECK(encoded == expected);

    sctp::SackChunk decoded;
    CHECK(sctp::decode_sack(encoded, decoded));
    CHECK(decoded.cumulative_tsn_ack == sack.cumulative_tsn_ack);
    CHECK(decoded.a_rwnd == sack.a_rwnd);
    CHECK(decoded.gap_ack_blocks == sack.gap_ack_blocks);
    CHECK(decoded.duplicate_tsns == sack.duplicate_tsns);

    std::vector<std::uint8_t> bad = encoded;
    bad[3] = 0x1FU;
    CHECK(!sctp::decode_sack(bad, decoded));

    sctp::ForwardTsnChunk forward;
    forward.new_cumulative_tsn = 0xFFFFFFFFU;
    forward.skipped_streams.push_back(sctp::SkippedStream{7U, 0xFFFFU});
    forward.skipped_streams.push_back(sctp::SkippedStream{0U, 0U});
    const std::vector<std::uint8_t> forward_encoded =
        sctp::encode_forward_tsn(forward);
    const std::vector<std::uint8_t> forward_expected = {
        0xC0U, 0x00U, 0x00U, 0x10U,
        0xFFU, 0xFFU, 0xFFU, 0xFFU,
        0x00U, 0x07U, 0xFFU, 0xFFU,
        0x00U, 0x00U, 0x00U, 0x00U,
    };
    CHECK(forward_encoded == forward_expected);
    sctp::ForwardTsnChunk forward_decoded;
    CHECK(sctp::decode_forward_tsn(forward_encoded, forward_decoded));
    CHECK(forward_decoded.new_cumulative_tsn ==
          forward.new_cumulative_tsn);
    CHECK(forward_decoded.skipped_streams == forward.skipped_streams);

    sctp::DataChunk data;
    data.tsn = 0x01020304U;
    data.stream_id = 0x0506U;
    data.ssn = 0x0708U;
    data.ppid = 0x090A0B0CU;
    data.unordered = true;
    data.begin = true;
    data.end = false;
    data.payload = bytes("abc");
    const std::vector<std::uint8_t> data_encoded =
        sctp::encode_data_chunk(data);
    CHECK(data_encoded.size() == 20U);
    CHECK(data_encoded[0] == 0x00U);
    CHECK(data_encoded[1] == 0x06U);
    CHECK(data_encoded[2] == 0x00U);
    CHECK(data_encoded[3] == 0x13U);
    CHECK(data_encoded[19] == 0x00U);

    sctp::DataChunk data_decoded;
    CHECK(sctp::decode_data_chunk(data_encoded, data_decoded));
    CHECK(data_decoded.tsn == data.tsn);
    CHECK(data_decoded.stream_id == data.stream_id);
    CHECK(data_decoded.ssn == data.ssn);
    CHECK(data_decoded.ppid == data.ppid);
    CHECK(data_decoded.unordered);
    CHECK(data_decoded.begin);
    CHECK(!data_decoded.end);
    CHECK(data_decoded.payload == data.payload);
}

void test_sender_fast_retransmit() {
    sctp::SenderConfig config;
    config.initial_tsn = 5000U;
    config.max_payload_per_chunk = 4U;
    sctp::Sender sender(config);

    auto first = sender.send(0U, bytes("aaaa"), false, 0U, 0U, 0U);
    auto second = sender.send(0U, bytes("bbbb"), false, 0U, 0U, 0U);
    auto third = sender.send(0U, bytes("cccc"), false, 0U, 0U, 0U);
    CHECK(first.chunks.size() == 1U);
    CHECK(first.chunks[0].tsn == 5000U);
    CHECK(second.chunks[0].tsn == 5001U);
    CHECK(third.chunks[0].tsn == 5002U);
    CHECK(sender.in_flight_bytes() == 12U);
    CHECK(sender.cumulative_tsn_ack() == 4999U);

    sctp::SackChunk sack;
    sack.cumulative_tsn_ack = 5000U;
    sack.a_rwnd = 1000U;
    sack.gap_ack_blocks.push_back(sctp::GapAckBlock{2U, 2U});

    auto sack_result = sender.on_sack(sack);
    CHECK(sack_result.newly_acked_chunks == 2U);
    CHECK(sack_result.newly_acked_bytes == 8U);
    CHECK(sack_result.retransmissions.empty());
    CHECK(sender.peer_a_rwnd() == 1000U);
    CHECK(sender.in_flight_bytes() == 4U);
    CHECK(sender.cumulative_tsn_ack() == 5000U);

    sack_result = sender.on_sack(sack);
    CHECK(sack_result.retransmissions.empty());
    sack_result = sender.on_sack(sack);
    CHECK(sack_result.retransmissions.size() == 1U);
    CHECK(sack_result.retransmissions[0].tsn == 5001U);
    CHECK(sack_result.retransmissions[0].stream_id == 0U);
    CHECK(sack_result.retransmissions[0].ssn == 1U);
    CHECK(sack_result.retransmissions[0].begin);
    CHECK(sack_result.retransmissions[0].end);
    CHECK(!sack_result.retransmissions[0].unordered);
    CHECK(sack_result.retransmissions[0].payload == bytes("bbbb"));

    sack.cumulative_tsn_ack = 5002U;
    sack.gap_ack_blocks.clear();
    sack_result = sender.on_sack(sack);
    CHECK(sack_result.retransmissions.empty());
    CHECK(sender.in_flight_bytes() == 0U);
    CHECK(sender.cumulative_tsn_ack() == 5002U);
}

void test_sender_gap_only_sack() {
    sctp::SenderConfig config;
    config.initial_tsn = 2000U;
    sctp::Sender sender(config);
    sender.send(0U, bytes("a"), false);
    sender.send(0U, bytes("b"), false);

    sctp::SackChunk sack;
    sack.cumulative_tsn_ack = 1999U;
    sack.a_rwnd = 777U;
    sack.gap_ack_blocks.push_back(sctp::GapAckBlock{2U, 2U});

    auto result = sender.on_sack(sack);
    CHECK(!result.ignored);
    CHECK(result.newly_acked_chunks == 1U);
    CHECK(sender.peer_a_rwnd() == 777U);
    CHECK(sender.cumulative_tsn_ack() == 1999U);
    CHECK(result.retransmissions.empty());

    result = sender.on_sack(sack);
    CHECK(result.retransmissions.empty());
    result = sender.on_sack(sack);
    CHECK(result.retransmissions.size() == 1U);
    CHECK(result.retransmissions[0].tsn == 2000U);
}

void test_sender_tsn_wraparound() {
    sctp::SenderConfig config;
    config.initial_tsn = 0xFFFFFFFFU;
    sctp::Sender sender(config);

    sender.send(0U, bytes("a"), false);
    sender.send(0U, bytes("b"), false);
    sender.send(0U, bytes("c"), false);
    CHECK(sender.last_sent_tsn() == 1U);

    sctp::SackChunk sack;
    sack.cumulative_tsn_ack = 0xFFFFFFFFU;
    sack.a_rwnd = 4096U;
    sack.gap_ack_blocks.push_back(sctp::GapAckBlock{2U, 2U});

    auto result = sender.on_sack(sack);
    CHECK(result.retransmissions.empty());
    CHECK(sender.cumulative_tsn_ack() == 0xFFFFFFFFU);
    CHECK(sender.in_flight_bytes() == 1U);

    result = sender.on_sack(sack);
    result = sender.on_sack(sack);
    CHECK(result.retransmissions.size() == 1U);
    CHECK(result.retransmissions[0].tsn == 0U);

    sack.cumulative_tsn_ack = 1U;
    sack.gap_ack_blocks.clear();
    result = sender.on_sack(sack);
    CHECK(result.retransmissions.empty());
    CHECK(sender.cumulative_tsn_ack() == 1U);
    CHECK(sender.in_flight_bytes() == 0U);
}

void test_sender_prsctp_expiry() {
    sctp::SenderConfig config;
    config.initial_tsn = 1000U;
    config.max_payload_per_chunk = 2U;
    sctp::Sender sender(config);

    auto message = sender.send(0U, bytes("abcde"), false, 100U, 0U, 10U);
    CHECK(message.chunks.size() == 3U);
    CHECK(message.chunks[0].tsn == 1000U);
    CHECK(message.chunks[0].ssn == 0U);
    CHECK(message.chunks[2].tsn == 1002U);

    auto unordered = sender.send(1U, bytes("u"), true, 0U, 0U, 20U);
    CHECK(unordered.chunks.size() == 1U);
    CHECK(unordered.chunks[0].tsn == 1003U);

    sctp::ExpireResult expired = sender.expire(109U);
    CHECK(expired.abandoned_message_ids.empty());
    CHECK(expired.forward_tsns.empty());
    CHECK(sender.in_flight_bytes() == 6U);

    expired = sender.expire(110U);
    CHECK(expired.abandoned_message_ids.size() == 1U);
    CHECK(expired.forward_tsns.size() == 1U);
    CHECK(sender.in_flight_bytes() == 1U);

    const sctp::ForwardTsnChunk& forward = expired.forward_tsns[0];
    CHECK(forward.new_cumulative_tsn == 1002U);
    CHECK(forward.skipped_streams.size() == 1U);
    CHECK(forward.skipped_streams[0] ==
          (sctp::SkippedStream{0U, 0U}));

    sctp::ForwardTsnChunk decoded;
    CHECK(sctp::decode_forward_tsn(sctp::encode_forward_tsn(forward),
                                   decoded));
    CHECK(decoded.skipped_streams.size() == 1U);

    sctp::ExpireResult again = sender.expire(110U);
    CHECK(again.abandoned_message_ids.empty());
    CHECK(again.forward_tsns.empty());

    sctp::SackChunk sack;
    sack.cumulative_tsn_ack = 1003U;
    sack.a_rwnd = 100U;
    auto sack_result = sender.on_sack(sack);
    CHECK(sack_result.retransmissions.empty());
    CHECK(sender.in_flight_bytes() == 0U);
    CHECK(sender.cumulative_tsn_ack() == 1003U);
}

void test_sender_prsctp_preserves_other_streams() {
    sctp::SenderConfig config;
    config.initial_tsn = 100U;
    config.max_payload_per_chunk = 4U;
    sctp::Sender sender(config);

    auto reliable = sender.send(1U, bytes("keep"), false, 1000U, 0U, 0U);
    auto expiring = sender.send(0U, bytes("drop"), false, 50U, 0U, 0U);
    CHECK(reliable.chunks[0].tsn == 100U);
    CHECK(expiring.chunks[0].tsn == 101U);

    auto expired = sender.expire(50U);
    CHECK(expired.abandoned_message_ids.size() == 1U);
    CHECK(expired.forward_tsns.size() == 1U);
    CHECK(expired.forward_tsns[0].skipped_streams.size() == 1U);
    CHECK(expired.forward_tsns[0].skipped_streams[0] ==
          (sctp::SkippedStream{0U, 0U}));
    CHECK(sender.in_flight_bytes() == 4U);

    sctp::SackChunk sack;
    sack.cumulative_tsn_ack = 100U;
    auto result = sender.on_sack(sack);
    CHECK(result.retransmissions.empty());
    CHECK(sender.in_flight_bytes() == 0U);
    CHECK(result.forward_tsns.size() == 1U);
    CHECK(result.forward_tsns[0].new_cumulative_tsn == 101U);
    CHECK(result.forward_tsns[0].skipped_streams.empty());
}

void test_forward_tsn_minimal_stream_entries() {
    sctp::SenderConfig config;
    config.initial_tsn = 1000U;
    config.max_payload_per_chunk = 4U;
    sctp::Sender sender(config);

    sender.send(0U, bytes("one!"), false, 100U, 0U, 0U);
    sender.send(0U, bytes("two!"), false, 100U, 0U, 0U);
    sender.send(2U, bytes("unord"), true, 100U, 0U, 0U);

    auto expired = sender.expire(100U);
    CHECK(expired.abandoned_message_ids.size() == 3U);
    CHECK(expired.forward_tsns.size() == 1U);
    const sctp::ForwardTsnChunk& forward = expired.forward_tsns[0];
    CHECK(forward.new_cumulative_tsn == 1003U);
    CHECK(forward.skipped_streams.size() == 1U);
    CHECK(forward.skipped_streams[0] ==
          (sctp::SkippedStream{0U, 1U}));
    CHECK(sender.in_flight_bytes() == 0U);
}

void test_end_to_end_prsctp() {
    sctp::SenderConfig sender_config;
    sender_config.initial_tsn = 100U;
    sender_config.max_payload_per_chunk = 2U;
    sctp::Sender sender(sender_config);

    sctp::ReceiverConfig receiver_config;
    receiver_config.initial_tsn = 100U;
    sctp::Receiver receiver(receiver_config);

    auto dropped = sender.send(0U, bytes("abcde"), false, 10U, 0U, 0U);
    CHECK(dropped.chunks.size() == 3U);

    auto first_delivery = receiver.receive(dropped.chunks[0]);
    CHECK(first_delivery.accepted);
    CHECK(first_delivery.delivered.empty());

    auto expired = sender.expire(10U);
    CHECK(expired.forward_tsns.size() == 1U);
    auto forward_delivery =
        receiver.receive_forward_tsn(expired.forward_tsns[0]);
    CHECK(forward_delivery.accepted);
    CHECK(receiver.cumulative_tsn_ack() == 102U);
    CHECK(receiver.next_ssn(0U) == 1U);
    CHECK(receiver.buffered_bytes() == 0U);

    auto following = sender.send(0U, bytes("ok"), false, 0U, 0U, 11U);
    CHECK(following.chunks[0].tsn == 103U);
    CHECK(following.chunks[0].ssn == 1U);
    auto final_delivery = receiver.receive(following.chunks[0]);
    CHECK(final_delivery.delivered.size() == 1U);
    CHECK(final_delivery.delivered[0].payload == bytes("ok"));
    CHECK(final_delivery.delivered[0].ssn == 1U);
}

}  // namespace

int main() {
    test_serial_arithmetic();
    test_sack_gaps_and_duplicates();
    test_multistream_no_head_of_line_block();
    test_fragmented_reassembly_out_of_order();
    test_ssn_wraparound();
    test_tsn_wraparound();
    test_forward_tsn_receiver_cleanup();
    test_wire_codecs();
    test_sender_fast_retransmit();
    test_sender_gap_only_sack();
    test_sender_tsn_wraparound();
    test_sender_prsctp_expiry();
    test_sender_prsctp_preserves_other_streams();
    test_forward_tsn_minimal_stream_entries();
    test_end_to_end_prsctp();

    if (failures != 0) {
        std::cerr << failures << " test check(s) failed\n";
        return 1;
    }
    std::cout << "all SCTP core tests passed\n";
    return 0;
}
