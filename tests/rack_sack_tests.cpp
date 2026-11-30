#include "rack_sack/rack_sack.hpp"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {

using namespace std::chrono_literals;
using rack_sack::AckResult;
using rack_sack::Config;
using rack_sack::LossReason;
using rack_sack::RackSack;
using rack_sack::Retransmission;
using rack_sack::SackBlock;
using rack_sack::SackOption;
using rack_sack::Scoreboard;
using rack_sack::Seq32;
using rack_sack::SeqRange;
using rack_sack::TimePoint;

int failures = 0;

void check(bool condition, const std::string& message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

void put_be32(std::uint8_t* data, Seq32 value) {
    data[0] = static_cast<std::uint8_t>((value >> 24U) & 0xFFU);
    data[1] = static_cast<std::uint8_t>((value >> 16U) & 0xFFU);
    data[2] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
    data[3] = static_cast<std::uint8_t>(value & 0xFFU);
}

bool queue_covers(const std::vector<Retransmission>& queue, Seq32 sequence,
                  Seq32 length) {
    for (const Retransmission& item : queue) {
        if (item.seq == sequence && item.length == length) {
            return true;
        }
    }
    return false;
}

void test_sequence_wrap_and_scoreboard() {
    check(rack_sack::seq::before(0xFFFFFFF0U, 0x00000010U),
          "sequence before wrap");
    check(!rack_sack::seq::before(0x00000010U, 0xFFFFFFF0U),
          "sequence after wrap");
    check(rack_sack::seq::add(0xFFFFFFF0U, 0x20U) == 0x00000010U,
          "sequence add wraps");
    check(rack_sack::seq::distance(0xFFFFFFF0U, 0x00000010U) == 0x20U,
          "sequence distance wraps");
    check(rack_sack::seq::in_range(0x00000000U, 0xFFFFFFF0U, 0x00000010U),
          "range spanning zero");

    Scoreboard scoreboard(0xFFFFFF00U);
    check(scoreboard.insert(0xFFFFFFF8U, 0x00000100U),
          "insert block spanning zero");
    check(scoreboard.insert(0x00000100U, 0x00000180U),
          "insert adjacent wrapped block");
    check(scoreboard.block_count() == 1U, "adjacent blocks merge");
    check(scoreboard.sacked_bytes() == 0x188U, "merged byte count");
    check(scoreboard.is_sacked(0x00000000U), "zero is SACKed");
    check(scoreboard.is_sacked(0x0000017FU), "last byte is SACKed");

    check(scoreboard.remove(0xFFFFFFFCU, 0x00000108U),
          "partial removal splits block");
    check(scoreboard.block_count() == 2U, "split creates two blocks");
    const std::vector<SeqRange> split = scoreboard.blocks();
    check(split[0].start == 0xFFFFFFF8U && split[0].end == 0xFFFFFFFCU,
          "left split edge");
    check(split[1].start == 0x00000108U && split[1].end == 0x00000180U,
          "right split edge");

    check(scoreboard.advance(0x00000000U), "advance SND.UNA across zero");
    check(scoreboard.block_count() == 1U, "cumulative ACK trims scoreboard");
    check(scoreboard.sacked_bytes() == 0x78U, "trimmed byte count");
    check(!scoreboard.is_sacked(0x00000100U), "hole is not SACKed");
    check(scoreboard.is_sacked(0x00000110U), "SACK after hole remains");
}

void test_sack_parsing_and_dsack() {
    std::uint8_t option_bytes[18] = {};
    option_bytes[0] = 5U;
    option_bytes[1] = 18U;
    put_be32(option_bytes + 2U, 0xFFFFF000U);
    put_be32(option_bytes + 6U, 0xFFFFF100U);
    put_be32(option_bytes + 10U, 0x00001000U);
    put_be32(option_bytes + 14U, 0x00001200U);

    const SackOption parsed =
        rack_sack::parse_sack_option(option_bytes, sizeof(option_bytes));
    check(!parsed.malformed, "complete SACK option parses");
    check(parsed.count == 2U, "two SACK blocks parse");
    check(rack_sack::is_dsack(parsed, 0U),
          "first block below SND.UNA is D-SACK");
    check(rack_sack::dsack_confirms(parsed, 0U, 0xFFFFF000U,
                                    0xFFFFF100U),
          "D-SACK confirms duplicate range");

    SackOption contained;
    contained.count = 2U;
    contained.blocks[0] = SackBlock{100U, 150U};
    contained.blocks[1] = SackBlock{50U, 200U};
    check(rack_sack::is_dsack(contained, 0U),
          "first block contained by second is D-SACK");

    std::uint8_t raw_blocks[16] = {};
    put_be32(raw_blocks, 0x00000100U);
    put_be32(raw_blocks + 4U, 0x00000200U);
    put_be32(raw_blocks + 8U, 0x00000300U);
    put_be32(raw_blocks + 12U, 0x00000400U);
    const SackOption raw =
        rack_sack::parse_sack_blocks(raw_blocks, sizeof(raw_blocks));
    check(!raw.malformed && raw.count == 2U, "raw SACK blocks parse");

    std::uint8_t malformed[11] = {};
    malformed[0] = 5U;
    malformed[1] = 11U;
    check(rack_sack::parse_sack_option(malformed, sizeof(malformed)).malformed,
          "bad SACK option length is rejected");
}

void test_dsack_expands_reo_window_and_suppresses_loss() {
    const TimePoint t0 = TimePoint{} + 1s;

    Config config;
    config.wc_delack = 5ms;
    RackSack reduced(1000U, config);
    reduced.on_send(1000U, 100U, t0);
    reduced.on_send(1100U, 100U, t0 + 1ms);
    reduced.on_send(1200U, 100U, t0 + 2ms);
    reduced.on_send(1300U, 100U, t0 + 3ms);

    const AckResult first =
        reduced.on_ack(1100U, std::vector<SackBlock>{}, t0 + 10ms);
    check(first.valid && first.advanced, "initial ACK advances");
    check(reduced.rack().has_sample, "RACK sampled initial ACK");
    check(reduced.rack().min_rtt == 10ms, "initial min RTT");
    check(reduced.rack().reo_wnd == 2500us,
          "reordering window starts at min RTT / 4");

    const std::vector<SackBlock> dsack_and_sack{
        SackBlock{1000U, 1100U},
        SackBlock{1300U, 1400U},
    };
    const AckResult dsack =
        reduced.on_ack(1100U, dsack_and_sack, t0 + 11ms);
    check(dsack.dsack, "duplicate ACK is recognized as D-SACK");
    check(dsack.newly_sacked == 100U, "second SACK block is accepted");
    check(dsack.sample_count == 1U, "D-SACK ACK supplies a valid sample");
    check(reduced.rack().reo_wnd == 4ms,
          "D-SACK linearly expands RACK.reo_wnd");
    check(reduced.rack().rtt == 8ms, "RACK RTT follows newest sample");

    const std::vector<Retransmission> not_lost =
        reduced.detect_losses(t0 + 12ms);
    check(not_lost.empty(),
          "expanded reo_wnd suppresses premature retransmission");
    check(reduced.next_reorder_timer().has_value() &&
              *reduced.next_reorder_timer() == t0 + 13ms,
          "next reorder wakeup is exact");

    RackSack baseline(1000U, config);
    baseline.on_send(1000U, 100U, t0);
    baseline.on_send(1100U, 100U, t0 + 1ms);
    baseline.on_send(1200U, 100U, t0 + 2ms);
    baseline.on_send(1300U, 100U, t0 + 3ms);
    (void)baseline.on_ack(1100U, std::vector<SackBlock>{}, t0 + 10ms);
    const AckResult no_dsack = baseline.on_ack(
        1100U, std::vector<SackBlock>{SackBlock{1300U, 1400U}},
        t0 + 11ms);
    check(!no_dsack.dsack, "plain duplicate ACK is not D-SACK");
    check(queue_covers(no_dsack.lost, 1100U, 100U),
          "without D-SACK the old window still marks loss");
}

void test_tlp_tail_probe_and_spurious_recovery() {
    const TimePoint t0 = TimePoint{} + 2s;
    Config config;
    config.wc_delack = 5ms;

    RackSack engine(4900U, config);
    engine.on_send(4900U, 100U, t0);
    (void)engine.on_ack(5000U, std::vector<SackBlock>{}, t0 + 10ms);
    engine.on_send(5000U, 100U, t0 + 10ms);

    check(engine.next_tlp_timer().has_value() &&
              *engine.next_tlp_timer() == t0 + 35ms,
          "single in-flight packet adds WCDelAckT");
    check(!engine.on_tlp_timer(t0 + 34ms).has_value(),
          "TLP does not fire early");

    const auto probe = engine.on_tlp_timer(t0 + 35ms);
    check(probe.has_value(), "tail loss probe fires");
    check(probe->seq == 5000U && probe->length == 100U,
          "TLP probes the tail segment");
    const auto tail = engine.segment_at(5000U);
    check(tail.has_value() && tail->retransmitted &&
              tail->transmissions == 2U,
          "TLP records retransmission timestamp and flag");
    check(!engine.on_tlp_timer(t0 + 36ms).has_value(),
          "TLP sends only one probe");

    engine.on_send(5100U, 100U, t0 + 36ms);
    const AckResult recovered = engine.on_ack(
        5100U, std::vector<SackBlock>{SackBlock{5000U, 5100U}},
        t0 + 37ms);
    check(recovered.valid && recovered.dsack,
          "post-TLP duplicate is recognized");
    check(recovered.tlp_recovered, "TLP recovery is detected");
    check(recovered.spurious_tlp_recovery,
          "D-SACK detects a spurious TLP retransmission");
}

void test_ambiguous_and_dsack_confirmed_samples() {
    const TimePoint t0 = TimePoint{} + 3s;

    RackSack ambiguous(100U);
    ambiguous.on_send(100U, 100U, t0);
    ambiguous.on_retransmit(100U, 100U, t0 + 5ms);
    const AckResult no_dsack =
        ambiguous.on_ack(200U, std::vector<SackBlock>{}, t0 + 10ms);
    check(no_dsack.sample_count == 0U,
          "retransmission without D-SACK is ambiguous");
    check(!ambiguous.rack().has_sample,
          "ambiguous delivery does not update RACK");

    RackSack confirmed(100U);
    confirmed.on_send(100U, 100U, t0);
    confirmed.on_retransmit(100U, 100U, t0 + 5ms);
    const AckResult with_dsack = confirmed.on_ack(
        200U, std::vector<SackBlock>{SackBlock{100U, 200U}},
        t0 + 10ms);
    check(with_dsack.dsack && with_dsack.sample_count == 1U,
          "D-SACK confirms a retransmitted sample");
    check(confirmed.rack().has_sample && confirmed.rack().rtt == 5ms,
          "confirmed sample updates RACK timestamp and RTT");
    check(confirmed.rack().min_rtt == 5ms, "confirmed sample updates min RTT");
}

void test_sack_reneging_and_rto_clear() {
    const TimePoint t0 = TimePoint{} + 4s;
    RackSack engine(100U);
    engine.on_send(100U, 300U, t0);
    (void)engine.on_ack(200U, std::vector<SackBlock>{}, t0 + 10ms);

    const AckResult sacked = engine.on_ack(
        200U, std::vector<SackBlock>{SackBlock{300U, 400U}},
        t0 + 11ms);
    check(sacked.newly_sacked == 100U, "SACK range is recorded");
    check(engine.scoreboard().is_sacked(300U), "SACK state visible");

    const AckResult reneged = engine.on_ack(
        200U, std::vector<SackBlock>{SackBlock{350U, 400U}},
        t0 + 12ms);
    check(reneged.reneging, "shrunken SACK report detects reneging");
    check(!engine.scoreboard().is_sacked(300U),
          "reneged range is removed from scoreboard");
    check(engine.scoreboard().is_sacked(350U),
          "still-reported SACK range is retained");
    const auto reneged_segment = engine.segment_at(300U);
    check(reneged_segment.has_value() && !reneged_segment->sacked,
          "reneged segment returns to the outstanding set");

    const std::vector<Retransmission> rto = engine.on_rto(t0 + 20ms);
    check(engine.scoreboard().empty(), "RTO clears all SACK marks");
    check(queue_covers(rto, 200U, 100U), "RTO queues unsacked hole");
    check(queue_covers(rto, 300U, 50U), "RTO queues reneged bytes");
    check(queue_covers(rto, 350U, 50U), "RTO queues previously SACKed bytes");
    const auto after_rto = engine.segment_at(350U);
    check(after_rto.has_value() && !after_rto->sacked && after_rto->lost,
          "RTO marks every outstanding segment lost");
    check(after_rto->loss_episodes > 0U, "RTO records loss episode");
}

void test_partial_retransmit_split() {
    const TimePoint t0 = TimePoint{} + 6s;
    RackSack engine(100U);
    engine.on_send(100U, 300U, t0);
    engine.on_retransmit(150U, 100U, t0 + 2ms);

    const auto first = engine.segment_at(100U);
    const auto middle = engine.segment_at(150U);
    const auto last = engine.segment_at(250U);
    check(first.has_value() && first->length == 50U &&
              first->transmissions == 1U,
          "partial retransmit keeps left piece untouched");
    check(middle.has_value() && middle->length == 100U &&
              middle->transmissions == 2U && middle->retransmitted,
          "partial retransmit records exact middle piece");
    check(middle->first_xmit_ts == t0 &&
              middle->last_xmit_ts == t0 + 2ms,
          "partial retransmit preserves first and last timestamps");
    check(last.has_value() && last->length == 150U &&
              last->transmissions == 1U,
          "partial retransmit keeps right piece untouched");
}

void test_rack_sequence_wrap() {
    const TimePoint t0 = TimePoint{} + 7s;
    RackSack engine(0xFFFFFFF0U);
    engine.on_send(0xFFFFFFF0U, 0x20U, t0);
    engine.on_send(0x00000010U, 0x20U, t0 + 1ms);

    const AckResult ack =
        engine.on_ack(0x00000010U, std::vector<SackBlock>{}, t0 + 10ms);
    check(ack.valid && ack.advanced, "ACK advances across 32-bit wrap");
    check(engine.snd_una() == 0x00000010U, "SND.UNA wrapped");
    check(engine.rack().end_seq == 0x00000010U, "RACK end_seq wrapped");

    const AckResult sack = engine.on_ack(
        0x00000010U,
        std::vector<SackBlock>{SackBlock{0x00000020U, 0x00000030U}},
        t0 + 11ms);
    check(sack.newly_sacked == 0x10U, "wrapped SACK range accepted");
    check(engine.rack().end_seq == 0x00000030U,
          "RACK end_seq tracks wrapped SACK block");
    const auto wrapped_tail = engine.segment_at(0x00000020U);
    check(wrapped_tail.has_value() && wrapped_tail->sacked,
          "wrapped tail segment is SACKed");
}

void test_empty_and_packet_threshold_helpers() {
    const TimePoint t0 = TimePoint{} + 5s;
    Config config;
    config.reorder_threshold = 2U;
    RackSack engine(1000U, config);
    engine.on_send(1000U, 100U, t0);
    (void)engine.on_ack(1100U, std::vector<SackBlock>{}, t0 + 10ms);
    engine.on_send(1100U, 100U, t0 + 10ms);
    engine.on_send(1200U, 100U, t0 + 10ms + 1us);
    engine.on_send(1300U, 100U, t0 + 10ms + 2us);
    const AckResult sacked = engine.on_ack(
        1100U,
        std::vector<SackBlock>{SackBlock{1200U, 1300U},
                               SackBlock{1300U, 1400U}},
        t0 + 10ms + 500us);
    check(sacked.lost.size() == 1U &&
              sacked.lost[0].seq == 1100U &&
              sacked.lost[0].reason == LossReason::PacketThreshold,
          "higher SACKed segments trigger packet-threshold loss");
}

}  // namespace

int main() {
    test_sequence_wrap_and_scoreboard();
    test_sack_parsing_and_dsack();
    test_dsack_expands_reo_window_and_suppresses_loss();
    test_tlp_tail_probe_and_spurious_recovery();
    test_ambiguous_and_dsack_confirmed_samples();
    test_sack_reneging_and_rto_clear();
    test_partial_retransmit_split();
    test_rack_sequence_wrap();
    test_empty_and_packet_threshold_helpers();

    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return EXIT_FAILURE;
    }
    std::cout << "all rack_sack tests passed\n";
    return EXIT_SUCCESS;
}
