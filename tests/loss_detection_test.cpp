#include "quic/rfc9002/loss_detection.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {

using namespace quic::rfc9002;
using std::chrono::milliseconds;

int failures = 0;

void Expect(bool condition, const std::string& message) {
  if (!condition) {
    std::cerr << "FAIL: " << message << '\n';
    ++failures;
  }
}

TimePoint T(std::int64_t milliseconds_since_epoch) {
  return TimePoint{} + milliseconds(milliseconds_since_epoch);
}

Duration Ms(std::int64_t milliseconds_value) {
  return std::chrono::duration_cast<Duration>(milliseconds(milliseconds_value));
}

bool Contains(const std::vector<LostPacket>& packets, std::uint64_t number) {
  return std::any_of(packets.begin(), packets.end(),
                     [number](const LostPacket& packet) {
                       return packet.packet_number == number;
                     });
}

bool Contains(const std::vector<std::uint64_t>& packets,
              std::uint64_t number) {
  return std::find(packets.begin(), packets.end(), number) != packets.end();
}

void SendEliciting(Rfc9002LossDetection& recovery,
                   PacketNumberSpace space,
                   std::uint64_t packet_number,
                   TimePoint sent_time,
                   std::uint64_t bytes = 1200) {
  Expect(recovery.OnPacketSent(space, packet_number, sent_time, bytes, true,
                               true),
         "packet should be accepted");
}

void TestSharedRttAndAckRules() {
  Rfc9002LossDetection recovery(EndpointRole::Client, 1200, T(0));

  SendEliciting(recovery, PacketNumberSpace::ApplicationData, 0, T(0));
  AckResult first =
      recovery.OnAckReceived(PacketNumberSpace::ApplicationData, 0, 0,
                             Ms(50), T(100));
  Expect(first.rtt_updated, "first ACK should establish an RTT sample");
  Expect(recovery.latest_rtt() == Ms(100), "latest_rtt should be 100ms");
  Expect(recovery.smoothed_rtt() == Ms(100),
         "first sample should initialize smoothed_rtt");
  Expect(recovery.rttvar() == Ms(50),
         "first sample should initialize rttvar to half the sample");
  Expect(recovery.min_rtt().has_value() && *recovery.min_rtt() == Ms(100),
         "first sample should initialize min_rtt");

  SendEliciting(recovery, PacketNumberSpace::ApplicationData, 1, T(120));
  const Duration smoothed_before = recovery.smoothed_rtt();
  AckResult duplicate =
      recovery.OnAckReceived(PacketNumberSpace::ApplicationData, 0, 0,
                             Ms(0), T(300));
  Expect(!duplicate.rtt_updated,
         "duplicate ACK must not create an RTT sample");
  Expect(recovery.smoothed_rtt() == smoothed_before,
         "duplicate ACK must not alter smoothed_rtt");

  // PN 2 is sent before PN 3. ACKing 3 first and then 2 must not use the
  // historically reordered ACK to refresh RTT.
  SendEliciting(recovery, PacketNumberSpace::ApplicationData, 2, T(320));
  SendEliciting(recovery, PacketNumberSpace::ApplicationData, 3, T(340));
  AckResult newest =
      recovery.OnAckReceived(PacketNumberSpace::ApplicationData, 3, 3,
                             Ms(0), T(420));
  Expect(newest.rtt_updated, "new largest ack-eliciting ACK updates RTT");
  const Duration smoothed_after_newest = recovery.smoothed_rtt();

  AckResult reordered =
      recovery.OnAckReceived(PacketNumberSpace::ApplicationData, 2, 2,
                             Ms(0), T(430));
  Expect(Contains(reordered.newly_acked_packets, 2),
         "out-of-order ACK should still acknowledge the packet");
  Expect(!reordered.rtt_updated,
         "historical out-of-order ACK must not update RTT");
  Expect(recovery.smoothed_rtt() == smoothed_after_newest,
         "historical out-of-order ACK must not alter smoothed_rtt");

  SendEliciting(recovery, PacketNumberSpace::ApplicationData, 4, T(500));
  recovery.OnPacketSent(PacketNumberSpace::ApplicationData, 5, T(500), 40,
                        false, false);
  AckResult non_eliciting =
      recovery.OnAckReceived(PacketNumberSpace::ApplicationData, 5, 5,
                             Ms(0), T(560));
  Expect(!non_eliciting.rtt_updated,
         "ACK of only non-ack-eliciting packets must not update RTT");
  Expect(Contains(non_eliciting.newly_acked_packets, 5),
         "non-ack-eliciting packet should be acknowledged");
}

void TestAckDelayAndMinRttFloor() {
  Rfc9002LossDetection recovery(EndpointRole::Client, 1200, T(0));
  recovery.SetHandshakeConfirmed(true, T(0));

  SendEliciting(recovery, PacketNumberSpace::ApplicationData, 0, T(0));
  recovery.OnAckReceived(PacketNumberSpace::ApplicationData, 0, 0, Ms(0),
                         T(100));
  Expect(recovery.smoothed_rtt() == Ms(100),
         "baseline RTT sample should be 100ms");

  SendEliciting(recovery, PacketNumberSpace::ApplicationData, 1, T(500));
  const AckResult result =
      recovery.OnAckReceived(PacketNumberSpace::ApplicationData, 1, 1, Ms(25),
                             T(700));
  Expect(result.rtt_updated, "ACK should update RTT after handshake");
  Expect(recovery.min_rtt().has_value() && *recovery.min_rtt() == Ms(100),
         "min_rtt must not subtract ACK delay");
  Expect(recovery.smoothed_rtt() == Duration(109375000),
         "adjusted RTT should subtract capped ACK delay");

  // Before handshake confirmation the same ACK delay must be ignored.
  Rfc9002LossDetection before_confirm(EndpointRole::Client, 1200, T(0));
  SendEliciting(before_confirm, PacketNumberSpace::ApplicationData, 0, T(0));
  before_confirm.OnAckReceived(PacketNumberSpace::ApplicationData, 0, 0,
                               Ms(0), T(100));
  SendEliciting(before_confirm, PacketNumberSpace::ApplicationData, 1,
                T(500));
  before_confirm.OnAckReceived(PacketNumberSpace::ApplicationData, 1, 1,
                               Ms(25), T(700));
  Expect(before_confirm.smoothed_rtt() == Duration(112500000),
         "ACK delay must be ignored before handshake confirmation");
  Expect(before_confirm.smoothed_rtt() > Ms(100),
         "unadjusted sample still contributes to smoothed_rtt");

  // If subtracting the delay would undercut min_rtt, adjusted_rtt stays at
  // least min_rtt.
  Rfc9002LossDetection floor_case(EndpointRole::Client, 1200, T(0));
  floor_case.SetHandshakeConfirmed(true, T(0));
  SendEliciting(floor_case, PacketNumberSpace::ApplicationData, 0, T(0));
  floor_case.OnAckReceived(PacketNumberSpace::ApplicationData, 0, 0, Ms(0),
                           T(100));
  SendEliciting(floor_case, PacketNumberSpace::ApplicationData, 1, T(500));
  floor_case.OnAckReceived(PacketNumberSpace::ApplicationData, 1, 1, Ms(25),
                           T(705));
  Expect(!floor_case.min_rtt().has_value() ||
             *floor_case.min_rtt() == Ms(100),
         "min_rtt must remain 100ms");
  Expect(floor_case.smoothed_rtt() >= Ms(100),
         "adjusted_rtt must never pull smoothed_rtt below min_rtt");
}

void TestPacketAndTimeThresholdLoss() {
  Rfc9002LossDetection packet_threshold(EndpointRole::Server, 1200, T(0));
  for (std::uint64_t packet_number = 0; packet_number < 6; ++packet_number) {
    SendEliciting(packet_threshold, PacketNumberSpace::Handshake,
                  packet_number, T(0));
  }
  AckResult ack = packet_threshold.OnAckReceived(
      PacketNumberSpace::Handshake, 5, 5, Ms(0), T(10));
  Expect(ack.lost_packets.size() == 3,
         "packet threshold should declare exactly three packets lost");
  Expect(Contains(ack.lost_packets, 0) && Contains(ack.lost_packets, 1) &&
             Contains(ack.lost_packets, 2),
         "packets three or more behind largest_acked are lost");
  Expect(packet_threshold.congestion_window() == 6600,
         "one loss event should halve cwnd exactly once");
  Expect(packet_threshold.bytes_in_flight() == 2400,
         "ACK and losses should release in-flight bytes");

  SendEliciting(packet_threshold, PacketNumberSpace::Handshake, 6, T(20));
  SendEliciting(packet_threshold, PacketNumberSpace::Handshake, 7, T(20));
  SendEliciting(packet_threshold, PacketNumberSpace::Handshake, 8, T(20));
  SendEliciting(packet_threshold, PacketNumberSpace::Handshake, 9, T(20));
  AckResult second = packet_threshold.OnAckReceived(
      PacketNumberSpace::Handshake, 9, 9, Ms(0), T(30));
  Expect(Contains(second.lost_packets, 6),
         "packet 6 should be lost by packet threshold");
  Expect(packet_threshold.congestion_window() == 3409,
         "a loss after recovery starts should halve cwnd once");

  SendEliciting(packet_threshold, PacketNumberSpace::Handshake, 10, T(20));
  SendEliciting(packet_threshold, PacketNumberSpace::Handshake, 11, T(20));
  SendEliciting(packet_threshold, PacketNumberSpace::Handshake, 12, T(20));
  AckResult same_recovery = packet_threshold.OnAckReceived(
      PacketNumberSpace::Handshake, 12, 12, Ms(0), T(31));
  Expect(Contains(same_recovery.lost_packets, 7) ||
             Contains(same_recovery.lost_packets, 8),
         "older packets in the same recovery period should still be lost");
  Expect(packet_threshold.congestion_window() == 3409,
         "cwnd must not be reduced again in the same recovery period");

  Rfc9002LossDetection time_threshold(EndpointRole::Server, 1200, T(0));
  for (std::uint64_t packet_number = 0; packet_number < 3; ++packet_number) {
    SendEliciting(time_threshold, PacketNumberSpace::Initial, packet_number,
                  T(0));
  }
  AckResult time_ack = time_threshold.OnAckReceived(
      PacketNumberSpace::Initial, 2, 2, Ms(0), T(500));
  Expect(time_ack.lost_packets.empty(),
         "time threshold should not expire before 1.125 * RTT");
  const std::optional<TimePoint> timer =
      time_threshold.GetLossDetectionTimer();
  Expect(timer.has_value(), "loss timer should be armed");
  Expect(timer.has_value() && *timer == T(562) + Duration(500000),
         "loss timer should be sent_time + 1.125 * RTT");
  Expect(timer.has_value() && *timer < T(1500),
         "loss timer should take precedence over the later PTO");

  TimeoutResult timeout = time_threshold.OnLossDetectionTimeout(
      T(562) + Duration(500000));
  Expect(timeout.type == TimeoutResult::Type::LossDetection,
         "loss timeout should run loss detection, not PTO");
  Expect(Contains(timeout.lost_packets, 0) &&
             Contains(timeout.lost_packets, 1),
         "time threshold should declare the two old packets lost");
  Expect(time_threshold.congestion_window() == 6600,
         "time-threshold loss event halves cwnd once");
}

void TestPtoSelectionAndBackoff() {
  Rfc9002LossDetection recovery(EndpointRole::Server, 1200, T(0));
  SendEliciting(recovery, PacketNumberSpace::Initial, 0, T(0));
  SendEliciting(recovery, PacketNumberSpace::Handshake, 0, T(50));
  SendEliciting(recovery, PacketNumberSpace::ApplicationData, 0, T(100));

  Expect(recovery.GetPtoBaseDuration(PacketNumberSpace::Initial) == Ms(999),
         "initial PTO should be 999ms");
  Expect(recovery.GetLossDetectionTimer() == std::optional<TimePoint>(T(999)),
         "Initial PTO should be the earliest of all three spaces");

  recovery.SetHandshakeConfirmed(true, T(200));
  Expect(recovery.GetPtoBaseDuration(PacketNumberSpace::ApplicationData) ==
             Ms(1024),
         "only ApplicationData adds max_ack_delay after confirmation");
  Expect(recovery.GetPtoBaseDuration(PacketNumberSpace::Handshake) == Ms(999),
         "Handshake PTO never adds max_ack_delay");
  Expect(recovery.GetLossDetectionTimer() == std::optional<TimePoint>(T(999)),
         "confirmed handshake should not delay the Initial PTO");

  recovery.OnAckReceived(PacketNumberSpace::Initial, 0, 0, Ms(0), T(300));
  Expect(recovery.GetLossDetectionTimer() == std::optional<TimePoint>(T(950)),
         "after Initial ACK, Handshake PTO becomes earliest");

  recovery.OnAckReceived(PacketNumberSpace::Handshake, 0, 0, Ms(0), T(500));
  const Duration app_pto = recovery.GetPtoDuration(
      PacketNumberSpace::ApplicationData);
  Expect(recovery.GetLossDetectionTimer() ==
             std::optional<TimePoint>(T(100) + app_pto),
         "remaining ApplicationData PTO should be selected last");

  Rfc9002LossDetection application_first(EndpointRole::Server, 1200, T(0));
  application_first.SetHandshakeConfirmed(true, T(0));
  SendEliciting(application_first, PacketNumberSpace::ApplicationData, 0,
                T(0));
  SendEliciting(application_first, PacketNumberSpace::Handshake, 0, T(100));
  SendEliciting(application_first, PacketNumberSpace::Initial, 0, T(200));
  Expect(application_first.GetLossDetectionTimer() ==
             std::optional<TimePoint>(T(1024)),
         "ApplicationData PTO can be earliest when it was sent first");

  Rfc9002LossDetection client(EndpointRole::Client, 1200, T(0));
  Expect(client.GetLossDetectionTimer() == std::optional<TimePoint>(T(999)),
         "client waiting for handshake arms a PTO even with no in-flight data");
  TimeoutResult first_pto = client.OnLossDetectionTimeout(T(999));
  Expect(first_pto.type == TimeoutResult::Type::Pto,
         "client PTO should fire");
  Expect(first_pto.probe_space == PacketNumberSpace::Initial,
         "client without in-flight packets probes Initial");
  Expect(client.pto_count() == 1, "PTO count should increment");
  Expect(client.GetLossDetectionTimer() ==
             std::optional<TimePoint>(T(2997)),
         "PTO backoff should double the 999ms base period");

  SendEliciting(client, PacketNumberSpace::Initial, 0, T(999));
  client.OnAckReceived(PacketNumberSpace::Initial, 0, 0, Ms(0), T(1000));
  Expect(client.pto_count() == 0, "valid ACK should reset pto_count");
  Expect(client.GetLossDetectionTimer() ==
             std::optional<TimePoint>(
                 T(1000) +
                 client.GetPtoDuration(PacketNumberSpace::Initial)),
         "client still waiting for handshake should re-arm from now");
  client.SetHandshakeConfirmed(true, T(1000));
  Expect(!client.IsLossDetectionTimerArmed(),
         "confirmed client with no in-flight data should have no timer");

  Rfc9002LossDetection reset_anchor(EndpointRole::Server, 1200, T(0));
  SendEliciting(reset_anchor, PacketNumberSpace::Initial, 0, T(0));
  SendEliciting(reset_anchor, PacketNumberSpace::Handshake, 0, T(0));
  reset_anchor.OnLossDetectionTimeout(T(999));
  SendEliciting(reset_anchor, PacketNumberSpace::Initial, 1, T(999));
  reset_anchor.OnAckReceived(PacketNumberSpace::Initial, 0, 0, Ms(0),
                             T(1000));
  Expect(reset_anchor.GetLossDetectionTimer() ==
             std::optional<TimePoint>(T(3000)),
         "resetting pto_count should discard the previous PTO anchor");
}

void TestAntiAmplificationAndDiscard() {
  Rfc9002LossDetection server(EndpointRole::Server, 1200, T(0));
  SendEliciting(server, PacketNumberSpace::Initial, 0, T(0));
  Expect(server.GetLossDetectionTimer() == std::optional<TimePoint>(T(999)),
         "server PTO armed before amplification limit");
  server.SetAntiAmplificationLimited(true, T(100));
  Expect(!server.IsLossDetectionTimerArmed(),
         "anti-amplification limit must pause PTO arming");
  server.SetAntiAmplificationLimited(false, T(200));
  Expect(server.GetLossDetectionTimer() == std::optional<TimePoint>(T(999)),
         "lifting anti-amplification limit should re-arm PTO");

  Rfc9002LossDetection no_pto(EndpointRole::Server, 1200, T(0));
  Expect(!no_pto.IsLossDetectionTimerArmed(),
         "server with no in-flight or pending handshake has no PTO");

  Rfc9002LossDetection discard(EndpointRole::Server, 1200, T(0));
  SendEliciting(discard, PacketNumberSpace::Initial, 0, T(0));
  SendEliciting(discard, PacketNumberSpace::Handshake, 0, T(100));
  SendEliciting(discard, PacketNumberSpace::ApplicationData, 0, T(200));
  Expect(discard.bytes_in_flight() == 3600,
         "three packets should contribute 3600 in-flight bytes");

  discard.OnPacketNumberSpaceDiscarded(PacketNumberSpace::Initial, T(300));
  Expect(discard.bytes_in_flight() == 2400,
         "discarding Initial keys should release Initial in-flight bytes");
  Expect(!discard.largest_acked(PacketNumberSpace::Initial).has_value(),
         "discarding a space should reset its largest_acked");
  Expect(discard.GetLossDetectionTimer() ==
             std::optional<TimePoint>(T(1099)),
         "timer should be recomputed for the next remaining space");

  discard.OnPacketNumberSpaceDiscarded(PacketNumberSpace::Handshake, T(300));
  Expect(discard.bytes_in_flight() == 1200,
         "discarding Handshake keys should release its in-flight bytes");
  Expect(discard.GetLossDetectionTimer() ==
             std::optional<TimePoint>(T(1199)),
         "ApplicationData PTO should now be the earliest");

  discard.OnPacketNumberSpaceDiscarded(PacketNumberSpace::ApplicationData,
                                       T(300));
  Expect(discard.bytes_in_flight() == 0,
         "discarding all spaces should leave zero in-flight bytes");
  Expect(!discard.IsLossDetectionTimerArmed(),
         "discarding all in-flight spaces should cancel the timer");
}

void TestPersistentCongestion() {
  Rfc9002LossDetection recovery(EndpointRole::Server, 1200, T(0));
  recovery.SetHandshakeConfirmed(true, T(0));

  SendEliciting(recovery, PacketNumberSpace::ApplicationData, 0, T(0));
  recovery.OnAckReceived(PacketNumberSpace::ApplicationData, 0, 0, Ms(0),
                         T(100));

  SendEliciting(recovery, PacketNumberSpace::ApplicationData, 1, T(200));
  SendEliciting(recovery, PacketNumberSpace::ApplicationData, 2, T(2200));
  SendEliciting(recovery, PacketNumberSpace::ApplicationData, 3, T(2500));
  AckResult result = recovery.OnAckReceived(
      PacketNumberSpace::ApplicationData, 3, 3, Ms(0), T(2600));

  Expect(Contains(result.lost_packets, 1) &&
             Contains(result.lost_packets, 2),
         "packets spanning a long interval should be declared lost");
  Expect(result.persistent_congestion,
         "a loss span greater than 3 * PTO is persistent congestion");
  Expect(recovery.congestion_window() == 2400,
         "persistent congestion resets cwnd to 2 * max_datagram_size");

  Rfc9002LossDetection short_gap(EndpointRole::Server, 1200, T(0));
  short_gap.SetHandshakeConfirmed(true, T(0));
  SendEliciting(short_gap, PacketNumberSpace::ApplicationData, 0, T(0));
  short_gap.OnAckReceived(PacketNumberSpace::ApplicationData, 0, 0, Ms(0),
                          T(100));
  SendEliciting(short_gap, PacketNumberSpace::ApplicationData, 1, T(200));
  SendEliciting(short_gap, PacketNumberSpace::ApplicationData, 2, T(300));
  SendEliciting(short_gap, PacketNumberSpace::ApplicationData, 3, T(400));
  AckResult short_result = short_gap.OnAckReceived(
      PacketNumberSpace::ApplicationData, 3, 3, Ms(0), T(500));
  Expect(!short_result.persistent_congestion,
         "a short loss span must not trigger persistent congestion");
  Expect(short_gap.congestion_window() != 2400,
         "ordinary recovery should not collapse cwnd to the minimum");

  Rfc9002LossDetection acknowledged_gap(EndpointRole::Server, 1200, T(0));
  acknowledged_gap.SetHandshakeConfirmed(true, T(0));
  SendEliciting(acknowledged_gap, PacketNumberSpace::ApplicationData, 0,
                T(0));
  acknowledged_gap.OnAckReceived(
      PacketNumberSpace::ApplicationData, 0, 0, Ms(0), T(100));
  SendEliciting(acknowledged_gap, PacketNumberSpace::ApplicationData, 1,
                T(200));
  SendEliciting(acknowledged_gap, PacketNumberSpace::ApplicationData, 2,
                T(1000));
  SendEliciting(acknowledged_gap, PacketNumberSpace::ApplicationData, 3,
                T(2200));
  SendEliciting(acknowledged_gap, PacketNumberSpace::ApplicationData, 4,
                T(2500));
  acknowledged_gap.OnAckReceived(PacketNumberSpace::ApplicationData, 2, 2,
                                 Ms(0), T(1100));
  AckResult far_ack = acknowledged_gap.OnAckReceived(
      PacketNumberSpace::ApplicationData, 4, 4, Ms(0), T(2600));
  Expect(!far_ack.persistent_congestion,
         "an acknowledged packet inside the interval breaks persistent "
         "congestion");
}

void TestNewRenoBasics() {
  NewRenoCongestionController congestion(1200);
  Expect(congestion.initial_window() == 12000,
         "RFC initial window for 1200-byte datagrams is 12000");
  Expect(congestion.minimum_window() == 2400,
         "minimum window is 2 * max_datagram_size");
  congestion.OnPacketSent(1200);
  congestion.OnPacketSent(1200);
  Expect(congestion.bytes_in_flight() == 2400,
         "NewReno should track bytes in flight");
  congestion.OnPacketAcked(1200, T(0));
  Expect(congestion.congestion_window() == 13200,
         "slow start grows cwnd by acknowledged bytes");
}

}  // namespace

int main() {
  TestSharedRttAndAckRules();
  TestAckDelayAndMinRttFloor();
  TestPacketAndTimeThresholdLoss();
  TestPtoSelectionAndBackoff();
  TestAntiAmplificationAndDiscard();
  TestPersistentCongestion();
  TestNewRenoBasics();

  if (failures != 0) {
    std::cerr << failures << " test assertion(s) failed\n";
    return EXIT_FAILURE;
  }
  std::cout << "all RFC 9002 loss detection tests passed\n";
  return EXIT_SUCCESS;
}
