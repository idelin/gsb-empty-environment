#ifndef QUIC_RFC9002_LOSS_DETECTION_HPP
#define QUIC_RFC9002_LOSS_DETECTION_HPP

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <utility>
#include <vector>

namespace quic {
namespace rfc9002 {

using Clock = std::chrono::steady_clock;
using TimePoint = Clock::time_point;
using Duration = Clock::duration;

inline constexpr Duration kGranularity = std::chrono::milliseconds(1);
inline constexpr Duration kInitialRtt = std::chrono::milliseconds(333);
inline constexpr Duration kDefaultMaxAckDelay = std::chrono::milliseconds(25);

inline constexpr std::size_t kPacketNumberSpaceCount = 3;
inline constexpr std::uint64_t kPacketThreshold = 3;
inline constexpr std::uint64_t kDefaultMaxDatagramSize = 1200;

enum class PacketNumberSpace : std::uint8_t {
  Initial = 0,
  Handshake = 1,
  ApplicationData = 2,
};

enum class EndpointRole : std::uint8_t {
  Client = 0,
  Server = 1,
};

inline constexpr std::size_t SpaceIndex(PacketNumberSpace space) noexcept {
  return static_cast<std::size_t>(space);
}

inline constexpr PacketNumberSpace kPacketNumberSpaces[kPacketNumberSpaceCount] = {
    PacketNumberSpace::Initial,
    PacketNumberSpace::Handshake,
    PacketNumberSpace::ApplicationData,
};

// Both fields are inclusive.
struct PacketNumberRange {
  std::uint64_t smallest = 0;
  std::uint64_t largest = 0;
};

struct SentPacket {
  PacketNumberSpace space = PacketNumberSpace::Initial;
  std::uint64_t packet_number = 0;
  TimePoint time_sent = TimePoint{};
  std::uint64_t bytes = 0;
  bool ack_eliciting = false;
  bool in_flight = true;
};

struct LostPacket {
  PacketNumberSpace space = PacketNumberSpace::Initial;
  std::uint64_t packet_number = 0;
  TimePoint time_sent = TimePoint{};
  std::uint64_t bytes = 0;
  bool ack_eliciting = false;
  bool in_flight = true;
};

struct AckFrame {
  std::uint64_t largest_acked = 0;
  std::vector<PacketNumberRange> ranges;
  Duration ack_delay = Duration::zero();
};

struct AckResult {
  std::vector<std::uint64_t> newly_acked_packets;
  std::uint64_t newly_acked_bytes = 0;
  std::vector<LostPacket> lost_packets;
  bool rtt_updated = false;
  bool recovery_started = false;
  bool persistent_congestion = false;
};

struct TimeoutResult {
  enum class Type : std::uint8_t {
    None = 0,
    LossDetection = 1,
    Pto = 2,
  };

  Type type = Type::None;
  PacketNumberSpace probe_space = PacketNumberSpace::Initial;
  std::vector<PacketNumberSpace> probe_spaces;
  std::vector<LostPacket> lost_packets;
  bool recovery_started = false;
  bool persistent_congestion = false;
};

// NewReno congestion control with the recovery-period rules from RFC 9002
// Section 7.3.2. A loss of a packet sent at or before recovery_start_time is
// part of an existing recovery period and therefore cannot halve cwnd again.
class NewRenoCongestionController {
 public:
  explicit NewRenoCongestionController(
      std::uint64_t max_datagram_size = kDefaultMaxDatagramSize)
      : max_datagram_size_(std::max<std::uint64_t>(max_datagram_size, 1)),
        minimum_window_(2 * max_datagram_size_),
        initial_window_(std::min<std::uint64_t>(
            10 * max_datagram_size_,
            std::max<std::uint64_t>(2 * max_datagram_size_, 14720))),
        congestion_window_(initial_window_),
        slow_start_threshold_(std::numeric_limits<std::uint64_t>::max()),
        recovery_start_time_(TimePoint::min()) {}

  std::uint64_t max_datagram_size() const noexcept {
    return max_datagram_size_;
  }

  std::uint64_t minimum_window() const noexcept { return minimum_window_; }

  std::uint64_t initial_window() const noexcept { return initial_window_; }

  std::uint64_t congestion_window() const noexcept {
    return congestion_window_;
  }

  std::uint64_t slow_start_threshold() const noexcept {
    return slow_start_threshold_;
  }

  std::uint64_t bytes_in_flight() const noexcept { return bytes_in_flight_; }

  bool in_recovery(TimePoint sent_time) const noexcept {
    return sent_time <= recovery_start_time_;
  }

  TimePoint recovery_start_time() const noexcept {
    return recovery_start_time_;
  }

  void OnPacketSent(std::uint64_t bytes) noexcept {
    bytes_in_flight_ = SaturatingAdd(bytes_in_flight_, bytes);
  }

  void OnPacketAcked(std::uint64_t bytes, TimePoint sent_time) noexcept {
    RemoveBytesInFlight(bytes);
    if (bytes == 0 || sent_time <= recovery_start_time_) {
      return;
    }

    if (congestion_window_ < slow_start_threshold_) {
      congestion_window_ = SaturatingAdd(congestion_window_, bytes);
      return;
    }

    const std::uint64_t increase =
        std::max<std::uint64_t>(1, (max_datagram_size_ * bytes) /
                                       std::max<std::uint64_t>(congestion_window_, 1));
    congestion_window_ = SaturatingAdd(congestion_window_, increase);
  }

  bool OnPacketsLost(std::uint64_t bytes,
                     TimePoint latest_lost_sent_time,
                     TimePoint now) noexcept {
    RemoveBytesInFlight(bytes);
    if (bytes == 0 || latest_lost_sent_time <= recovery_start_time_) {
      return false;
    }

    recovery_start_time_ = now;
    congestion_window_ =
        std::max<std::uint64_t>(congestion_window_ / 2, minimum_window_);
    slow_start_threshold_ = congestion_window_;
    return true;
  }

  void OnPersistentCongestion(TimePoint now) noexcept {
    recovery_start_time_ = now;
    congestion_window_ = minimum_window_;
    slow_start_threshold_ = minimum_window_;
  }

  void RemoveBytesInFlight(std::uint64_t bytes) noexcept {
    bytes_in_flight_ = bytes >= bytes_in_flight_ ? 0 : bytes_in_flight_ - bytes;
  }

  void SetInitialCongestionWindow(std::uint64_t window) noexcept {
    initial_window_ = std::max<std::uint64_t>(window, minimum_window_);
    congestion_window_ = initial_window_;
  }

  void Reset() noexcept {
    bytes_in_flight_ = 0;
    congestion_window_ = initial_window_;
    slow_start_threshold_ = std::numeric_limits<std::uint64_t>::max();
    recovery_start_time_ = TimePoint::min();
  }

 private:
  static std::uint64_t SaturatingAdd(std::uint64_t lhs,
                                     std::uint64_t rhs) noexcept {
    if (rhs > std::numeric_limits<std::uint64_t>::max() - lhs) {
      return std::numeric_limits<std::uint64_t>::max();
    }
    return lhs + rhs;
  }

  std::uint64_t max_datagram_size_;
  std::uint64_t minimum_window_;
  std::uint64_t initial_window_;
  std::uint64_t congestion_window_;
  std::uint64_t slow_start_threshold_;
  std::uint64_t bytes_in_flight_ = 0;
  TimePoint recovery_start_time_;
};

class Rfc9002LossDetection {
 public:
  explicit Rfc9002LossDetection(
      EndpointRole role = EndpointRole::Client,
      std::uint64_t max_datagram_size = kDefaultMaxDatagramSize,
      TimePoint now = Clock::now())
      : role_(role),
        congestion_(max_datagram_size),
        smoothed_rtt_(kInitialRtt),
        rttvar_(kInitialRtt / 2),
        max_ack_delay_(kDefaultMaxAckDelay),
        last_now_(now) {
    UpdateTimer(now);
  }

  EndpointRole role() const noexcept { return role_; }

  bool handshake_confirmed() const noexcept { return handshake_confirmed_; }

  bool anti_amplification_limited() const noexcept {
    return anti_amplification_limited_;
  }

  bool peer_completed_address_validation() const noexcept {
    return peer_completed_address_validation_;
  }

  Duration smoothed_rtt() const noexcept { return smoothed_rtt_; }

  Duration rttvar() const noexcept { return rttvar_; }

  Duration latest_rtt() const noexcept { return latest_rtt_; }

  std::optional<Duration> min_rtt() const noexcept { return min_rtt_; }

  bool has_rtt_sample() const noexcept { return has_rtt_sample_; }

  Duration max_ack_delay() const noexcept { return max_ack_delay_; }

  std::uint32_t pto_count() const noexcept { return pto_count_; }

  std::optional<TimePoint> GetLossDetectionTimer() const noexcept {
    return loss_detection_timer_;
  }

  std::optional<TimePoint> loss_detection_timer() const noexcept {
    return loss_detection_timer_;
  }

  bool IsLossDetectionTimerArmed() const noexcept {
    return loss_detection_timer_.has_value();
  }

  const NewRenoCongestionController& congestion_controller() const noexcept {
    return congestion_;
  }

  NewRenoCongestionController& congestion_controller() noexcept {
    return congestion_;
  }

  std::uint64_t bytes_in_flight() const noexcept {
    return congestion_.bytes_in_flight();
  }

  std::uint64_t congestion_window() const noexcept {
    return congestion_.congestion_window();
  }

  std::optional<std::uint64_t> largest_acked(
      PacketNumberSpace space) const noexcept {
    return spaces_[SpaceIndex(space)].largest_acked;
  }

  std::optional<TimePoint> loss_time(PacketNumberSpace space) const noexcept {
    const SpaceState& state = spaces_[SpaceIndex(space)];
    if (!state.loss_time.has_value()) {
      return std::nullopt;
    }
    return *state.loss_time;
  }

  std::optional<TimePoint> time_of_last_ack_eliciting_packet(
      PacketNumberSpace space) const noexcept {
    return spaces_[SpaceIndex(space)].time_of_last_ack_eliciting_packet;
  }

  std::size_t packets_in_flight(PacketNumberSpace space) const noexcept {
    const SpaceState& state = spaces_[SpaceIndex(space)];
    std::size_t count = 0;
    for (const auto& entry : state.sent_packets) {
      if (entry.second.in_flight) {
        ++count;
      }
    }
    return count;
  }

  // Returns false when the exact packet number already exists in the space.
  bool OnPacketSent(PacketNumberSpace space,
                    std::uint64_t packet_number,
                    TimePoint sent_time,
                    std::uint64_t bytes,
                    bool ack_eliciting,
                    bool in_flight = true) {
    SpaceState& state = spaces_[SpaceIndex(space)];
    if (state.sent_packets.find(packet_number) != state.sent_packets.end()) {
      return false;
    }

    SentPacket packet;
    packet.space = space;
    packet.packet_number = packet_number;
    packet.time_sent = sent_time;
    packet.bytes = bytes;
    packet.ack_eliciting = ack_eliciting;
    packet.in_flight = in_flight;
    state.sent_packets.emplace(packet_number, packet);

    if (in_flight) {
      congestion_.OnPacketSent(bytes);
    }
    if (in_flight && ack_eliciting) {
      state.time_of_last_ack_eliciting_packet = sent_time;
    }

    last_now_ = sent_time;
    UpdateTimer(sent_time);
    return true;
  }

  AckResult OnAckReceived(PacketNumberSpace space,
                          const AckFrame& ack,
                          TimePoint now) {
    AckResult result;
    SpaceState& state = spaces_[SpaceIndex(space)];

    std::optional<SentPacket> newly_acked_largest;
    bool largest_acked_is_new = false;
    if (!state.largest_acked.has_value() ||
        ack.largest_acked > *state.largest_acked) {
      largest_acked_is_new = true;
    }

    bool any_newly_acked_ack_eliciting = false;
    for (auto it = state.sent_packets.begin(); it != state.sent_packets.end();) {
      const SentPacket& packet = it->second;
      if (!IsPacketAcked(ack.ranges, packet.packet_number)) {
        ++it;
        continue;
      }

      if (packet.ack_eliciting) {
        any_newly_acked_ack_eliciting = true;
      }
      if (largest_acked_is_new && packet.packet_number == ack.largest_acked) {
        newly_acked_largest = packet;
      }

      result.newly_acked_packets.push_back(packet.packet_number);
      if (packet.in_flight) {
        result.newly_acked_bytes =
            SaturatingAdd(result.newly_acked_bytes, packet.bytes);
        congestion_.OnPacketAcked(packet.bytes, packet.time_sent);
      }
      RecordAcknowledgedPacket(packet.time_sent);
      it = state.sent_packets.erase(it);
    }

    if (largest_acked_is_new &&
        (!state.largest_acked.has_value() ||
         ack.largest_acked > *state.largest_acked)) {
      state.largest_acked = ack.largest_acked;
    }

    if (any_newly_acked_ack_eliciting) {
      pto_count_ = 0;
      pto_anchor_.reset();
    }

    if (largest_acked_is_new && newly_acked_largest.has_value() &&
        any_newly_acked_ack_eliciting) {
      UpdateRtt(space, now - newly_acked_largest->time_sent, ack.ack_delay);
      result.rtt_updated = true;
    }

    std::vector<LostPacket> lost;
    result.recovery_started =
        DetectAndRemoveLostPackets(space, now, lost);
    result.lost_packets = std::move(lost);
    result.persistent_congestion =
        EvaluatePersistentCongestion(now);

    last_now_ = now;
    UpdateTimer(now);
    return result;
  }

  AckResult OnAckReceived(PacketNumberSpace space,
                          std::uint64_t largest_acked,
                          const std::vector<PacketNumberRange>& ranges,
                          Duration ack_delay,
                          TimePoint now) {
    AckFrame ack;
    ack.largest_acked = largest_acked;
    ack.ranges = ranges;
    ack.ack_delay = ack_delay;
    return OnAckReceived(space, ack, now);
  }

  AckResult OnAckReceived(PacketNumberSpace space,
                          std::uint64_t smallest_acked,
                          std::uint64_t largest_acked,
                          Duration ack_delay,
                          TimePoint now) {
    AckFrame ack;
    ack.largest_acked = largest_acked;
    ack.ranges.push_back(PacketNumberRange{smallest_acked, largest_acked});
    ack.ack_delay = ack_delay;
    return OnAckReceived(space, ack, now);
  }

  TimeoutResult OnLossDetectionTimeout(TimePoint now) {
    TimeoutResult result;

    const auto loss_time_and_space = GetLossTimeAndSpace();
    if (loss_time_and_space.has_value()) {
      result.type = TimeoutResult::Type::LossDetection;
      result.probe_space = loss_time_and_space->second;
      result.recovery_started =
          DetectAndRemoveLostPackets(loss_time_and_space->second, now,
                                     result.lost_packets);
      result.persistent_congestion = EvaluatePersistentCongestion(now);
      last_now_ = now;
      UpdateTimer(now);
      return result;
    }

    if (anti_amplification_limited_) {
      last_now_ = now;
      UpdateTimer(now);
      return result;
    }

    const bool has_in_flight = HasAckElicitingInFlight();
    if (!has_in_flight) {
      if (role_ != EndpointRole::Client || handshake_confirmed_) {
        last_now_ = now;
        UpdateTimer(now);
        return result;
      }

      result.type = TimeoutResult::Type::Pto;
      result.probe_space = PacketNumberSpace::Initial;
      result.probe_spaces.push_back(PacketNumberSpace::Initial);
      ++pto_count_;
      pto_anchor_ = now;
      last_now_ = now;
      UpdateTimer(now);
      return result;
    }

    const auto pto_time_and_space = GetPtoTimeAndSpace(now);
    if (!pto_time_and_space.has_value()) {
      last_now_ = now;
      UpdateTimer(now);
      return result;
    }

    result.type = TimeoutResult::Type::Pto;
    result.probe_space = pto_time_and_space->second;
    result.probe_spaces.push_back(pto_time_and_space->second);
    ++pto_count_;
    pto_anchor_ = now;
    last_now_ = now;
    UpdateTimer(now);
    return result;
  }

  void OnPacketNumberSpaceDiscarded(PacketNumberSpace space,
                                    TimePoint now) {
    SpaceState& state = spaces_[SpaceIndex(space)];
    for (const auto& entry : state.sent_packets) {
      if (entry.second.in_flight) {
        congestion_.RemoveBytesInFlight(entry.second.bytes);
      }
    }

    state.sent_packets.clear();
    state.largest_acked.reset();
    state.loss_time.reset();
    state.time_of_last_ack_eliciting_packet.reset();

    lost_records_.erase(
        std::remove_if(lost_records_.begin(), lost_records_.end(),
                       [space](const LostRecord& record) {
                         return record.space == space;
                       }),
        lost_records_.end());

    last_now_ = now;
    UpdateTimer(now);
  }

  void OnPacketNumberSpaceDiscarded(PacketNumberSpace space) {
    OnPacketNumberSpaceDiscarded(space, last_now_);
  }

  void SetHandshakeConfirmed(bool confirmed, TimePoint now) {
    handshake_confirmed_ = confirmed;
    last_now_ = now;
    UpdateTimer(now);
  }

  void SetHandshakeConfirmed(bool confirmed) {
    SetHandshakeConfirmed(confirmed, last_now_);
  }

  void OnHandshakeConfirmed(TimePoint now) {
    SetHandshakeConfirmed(true, now);
  }

  void OnHandshakeConfirmed() {
    SetHandshakeConfirmed(true);
  }

  void SetAntiAmplificationLimited(bool limited, TimePoint now) {
    anti_amplification_limited_ = limited;
    last_now_ = now;
    UpdateTimer(now);
  }

  void SetAntiAmplificationLimited(bool limited) {
    SetAntiAmplificationLimited(limited, last_now_);
  }

  void SetPeerCompletedAddressValidation(bool completed, TimePoint now) {
    peer_completed_address_validation_ = completed;
    last_now_ = now;
    UpdateTimer(now);
  }

  void SetPeerCompletedAddressValidation(bool completed) {
    SetPeerCompletedAddressValidation(completed, last_now_);
  }

  void SetMaxAckDelay(Duration max_ack_delay, TimePoint now) {
    max_ack_delay_ = std::max<Duration>(max_ack_delay, Duration::zero());
    last_now_ = now;
    UpdateTimer(now);
  }

  void SetMaxAckDelay(Duration max_ack_delay) {
    SetMaxAckDelay(max_ack_delay, last_now_);
  }

  Duration GetPtoBaseDuration(PacketNumberSpace space) const noexcept {
    Duration duration =
        smoothed_rtt_ + std::max<Duration>(4 * rttvar_, kGranularity);
    if (space == PacketNumberSpace::ApplicationData && handshake_confirmed_) {
      duration += max_ack_delay_;
    }
    return duration;
  }

  Duration GetPtoDuration(PacketNumberSpace space) const noexcept {
    return ApplyPtoBackoff(GetPtoBaseDuration(space));
  }

  Duration GetLossDelay() const noexcept {
    const Duration rtt = std::max<Duration>(latest_rtt_, smoothed_rtt_);
    const Duration scaled = (rtt * 9) / 8;
    return std::max<Duration>(scaled, kGranularity);
  }

 private:
  struct SpaceState {
    std::map<std::uint64_t, SentPacket> sent_packets;
    std::optional<std::uint64_t> largest_acked;
    std::optional<TimePoint> loss_time;
    std::optional<TimePoint> time_of_last_ack_eliciting_packet;
  };

  struct LostRecord {
    TimePoint time_sent;
    PacketNumberSpace space;
  };

  static std::uint64_t SaturatingAdd(std::uint64_t lhs,
                                     std::uint64_t rhs) noexcept {
    if (rhs > std::numeric_limits<std::uint64_t>::max() - lhs) {
      return std::numeric_limits<std::uint64_t>::max();
    }
    return lhs + rhs;
  }

  static bool IsPacketAcked(const std::vector<PacketNumberRange>& ranges,
                            std::uint64_t packet_number) noexcept {
    for (const PacketNumberRange& range : ranges) {
      if (range.smallest <= range.largest &&
          packet_number >= range.smallest &&
          packet_number <= range.largest) {
        return true;
      }
    }
    return false;
  }

  static TimePoint SaturatingAddTime(TimePoint time,
                                     Duration duration) noexcept {
    if (duration <= Duration::zero()) {
      return time;
    }
    if (time >= TimePoint::max() - duration) {
      return TimePoint::max();
    }
    return time + duration;
  }

  static TimePoint SaturatingSubTime(TimePoint time,
                                     Duration duration) noexcept {
    if (duration <= Duration::zero()) {
      return time;
    }
    if (time <= TimePoint::min() + duration) {
      return TimePoint::min();
    }
    return time - duration;
  }

  Duration ApplyPtoBackoff(Duration duration) const noexcept {
    constexpr std::uint32_t kMaximumShift = 20;
    const std::uint32_t shift =
        std::min<std::uint32_t>(pto_count_, kMaximumShift);
    const std::int64_t factor = std::int64_t{1} << shift;
    const auto maximum = std::numeric_limits<typename Duration::rep>::max();
    if (duration.count() > maximum / factor) {
      return Duration::max();
    }
    return duration * factor;
  }

  void UpdateRtt(PacketNumberSpace space,
                 Duration latest_rtt,
                 Duration ack_delay) {
    if (latest_rtt < Duration::zero()) {
      latest_rtt = Duration::zero();
    }
    latest_rtt_ = latest_rtt;

    if (!min_rtt_.has_value() || latest_rtt < *min_rtt_) {
      min_rtt_ = latest_rtt;
    }

    if (!has_rtt_sample_) {
      smoothed_rtt_ = latest_rtt;
      rttvar_ = latest_rtt / 2;
      has_rtt_sample_ = true;
      return;
    }

    Duration effective_ack_delay = Duration::zero();
    if (space == PacketNumberSpace::ApplicationData &&
        handshake_confirmed_) {
      effective_ack_delay =
          std::min(std::max(ack_delay, Duration::zero()), max_ack_delay_);
    }

    Duration adjusted_rtt = latest_rtt;
    if (latest_rtt >= *min_rtt_ + effective_ack_delay) {
      adjusted_rtt = latest_rtt - effective_ack_delay;
    }
    adjusted_rtt = std::max(adjusted_rtt, *min_rtt_);

    const Duration difference =
        smoothed_rtt_ >= adjusted_rtt ? smoothed_rtt_ - adjusted_rtt
                                      : adjusted_rtt - smoothed_rtt_;
    rttvar_ = (3 * rttvar_ + difference) / 4;
    smoothed_rtt_ = (7 * smoothed_rtt_ + adjusted_rtt) / 8;
  }

  bool DetectAndRemoveLostPackets(PacketNumberSpace space,
                                  TimePoint now,
                                  std::vector<LostPacket>& lost_packets) {
    SpaceState& state = spaces_[SpaceIndex(space)];
    state.loss_time.reset();
    if (!state.largest_acked.has_value()) {
      return false;
    }

    const std::uint64_t largest_acked = *state.largest_acked;
    const Duration loss_delay = GetLossDelay();
    const TimePoint lost_send_time = SaturatingSubTime(now, loss_delay);

    std::vector<std::uint64_t> to_remove;
    std::optional<TimePoint> next_loss_time;

    for (const auto& entry : state.sent_packets) {
      const SentPacket& packet = entry.second;
      if (packet.packet_number >= largest_acked) {
        continue;
      }

      const bool packet_threshold_lost =
          largest_acked - packet.packet_number >= kPacketThreshold;
      const bool time_threshold_lost = packet.time_sent <= lost_send_time;

      if (packet.in_flight &&
          (packet_threshold_lost || time_threshold_lost)) {
        LostPacket lost;
        lost.space = packet.space;
        lost.packet_number = packet.packet_number;
        lost.time_sent = packet.time_sent;
        lost.bytes = packet.bytes;
        lost.ack_eliciting = packet.ack_eliciting;
        lost.in_flight = packet.in_flight;
        lost_packets.push_back(lost);
        to_remove.push_back(packet.packet_number);
        continue;
      }

      if (packet.in_flight) {
        const TimePoint candidate =
            SaturatingAddTime(packet.time_sent, loss_delay);
        if (!next_loss_time.has_value() || candidate < *next_loss_time) {
          next_loss_time = candidate;
        }
      }
    }

    bool started_recovery = false;
    if (!lost_packets.empty()) {
      std::uint64_t lost_bytes = 0;
      TimePoint latest_lost_sent_time = TimePoint::min();
      for (const LostPacket& lost : lost_packets) {
        lost_bytes = SaturatingAdd(lost_bytes, lost.bytes);
        latest_lost_sent_time =
            std::max(latest_lost_sent_time, lost.time_sent);
      }
      started_recovery = congestion_.OnPacketsLost(
          lost_bytes, latest_lost_sent_time, now);
      RecordLostPackets(lost_packets);
    }

    for (std::uint64_t packet_number : to_remove) {
      state.sent_packets.erase(packet_number);
    }

    state.loss_time = next_loss_time;
    return started_recovery;
  }

  std::optional<std::pair<TimePoint, PacketNumberSpace>>
  GetLossTimeAndSpace() const {
    std::optional<std::pair<TimePoint, PacketNumberSpace>> earliest;
    for (PacketNumberSpace space : kPacketNumberSpaces) {
      const std::optional<TimePoint> candidate =
          spaces_[SpaceIndex(space)].loss_time;
      if (candidate.has_value() &&
          (!earliest.has_value() || *candidate < earliest->first)) {
        earliest = std::make_pair(*candidate, space);
      }
    }
    return earliest;
  }

  std::optional<std::pair<TimePoint, PacketNumberSpace>>
  GetPtoTimeAndSpace(TimePoint /*now*/) const {
    std::optional<std::pair<TimePoint, PacketNumberSpace>> earliest;

    for (PacketNumberSpace space : kPacketNumberSpaces) {
      const SpaceState& state = spaces_[SpaceIndex(space)];
      if (!HasAckElicitingInFlight(space) ||
          !state.time_of_last_ack_eliciting_packet.has_value()) {
        continue;
      }

      TimePoint anchor = *state.time_of_last_ack_eliciting_packet;
      if (pto_anchor_.has_value() && *pto_anchor_ > anchor) {
        anchor = *pto_anchor_;
      }
      const TimePoint candidate =
          SaturatingAddTime(anchor, GetPtoDuration(space));
      if (!earliest.has_value() || candidate < earliest->first ||
          (candidate == earliest->first && space < earliest->second)) {
        earliest = std::make_pair(candidate, space);
      }
    }
    return earliest;
  }

  bool HasAckElicitingInFlight(PacketNumberSpace space) const noexcept {
    const SpaceState& state = spaces_[SpaceIndex(space)];
    for (const auto& entry : state.sent_packets) {
      if (entry.second.in_flight && entry.second.ack_eliciting) {
        return true;
      }
    }
    return false;
  }

  bool HasAckElicitingInFlight() const noexcept {
    for (PacketNumberSpace space : kPacketNumberSpaces) {
      if (HasAckElicitingInFlight(space)) {
        return true;
      }
    }
    return false;
  }

  void UpdateTimer(TimePoint now) {
    const auto loss_time_and_space = GetLossTimeAndSpace();
    if (loss_time_and_space.has_value()) {
      loss_detection_timer_ = loss_time_and_space->first;
      return;
    }

    if (anti_amplification_limited_) {
      loss_detection_timer_.reset();
      return;
    }

    if (!HasAckElicitingInFlight()) {
      if (role_ == EndpointRole::Client && !handshake_confirmed_) {
        loss_detection_timer_ =
            SaturatingAddTime(now, GetPtoDuration(PacketNumberSpace::Initial));
        return;
      }
      loss_detection_timer_.reset();
      return;
    }

    const auto pto_time_and_space = GetPtoTimeAndSpace(now);
    if (!pto_time_and_space.has_value()) {
      loss_detection_timer_.reset();
      return;
    }
    loss_detection_timer_ = pto_time_and_space->first;
  }

  void RecordAcknowledgedPacket(TimePoint sent_time) {
    acknowledged_send_times_.push_back(sent_time);
    std::sort(acknowledged_send_times_.begin(),
              acknowledged_send_times_.end());
  }

  void RecordLostPackets(const std::vector<LostPacket>& lost_packets) {
    for (const LostPacket& lost : lost_packets) {
      if (lost.in_flight && lost.ack_eliciting) {
        lost_records_.push_back(LostRecord{lost.time_sent, lost.space});
      }
    }
    std::sort(lost_records_.begin(), lost_records_.end(),
              [](const LostRecord& lhs, const LostRecord& rhs) {
                return lhs.time_sent < rhs.time_sent;
              });
  }

  bool EvaluatePersistentCongestion(TimePoint now) {
    if (!has_rtt_sample_ || lost_records_.empty()) {
      PrunePersistentHistory();
      return false;
    }

    TimePoint earliest_lost = lost_records_.front().time_sent;
    TimePoint latest_lost = lost_records_.back().time_sent;
    PacketNumberSpace latest_space = lost_records_.back().space;

    bool has_boundary = false;
    for (TimePoint acknowledged : acknowledged_send_times_) {
      if (acknowledged > earliest_lost && acknowledged < latest_lost) {
        earliest_lost = acknowledged;
        has_boundary = true;
      }
    }

    // A still-outstanding packet inside the interval also proves that the
    // interval was not a contiguous run of lost packets.
    for (PacketNumberSpace space : kPacketNumberSpaces) {
      const SpaceState& state = spaces_[SpaceIndex(space)];
      for (const auto& entry : state.sent_packets) {
        const SentPacket& packet = entry.second;
        if (packet.in_flight && packet.ack_eliciting &&
            packet.time_sent > earliest_lost &&
            packet.time_sent < latest_lost) {
          earliest_lost = packet.time_sent;
          has_boundary = true;
        }
      }
    }

    const auto first_after_boundary =
        has_boundary
            ? std::upper_bound(
                  lost_records_.begin(), lost_records_.end(), earliest_lost,
                  [](TimePoint value, const LostRecord& record) {
                    return value < record.time_sent;
                  })
            : lost_records_.begin();

    if (first_after_boundary == lost_records_.end()) {
      PrunePersistentHistory();
      return false;
    }

    const TimePoint effective_earliest = first_after_boundary->time_sent;
    const Duration pto = GetPtoBaseDuration(latest_space);
    const Duration persistent_threshold = 3 * pto;
    if (latest_lost - effective_earliest > persistent_threshold) {
      congestion_.OnPersistentCongestion(now);
      lost_records_.clear();
      acknowledged_send_times_.clear();
      return true;
    }

    PrunePersistentHistory();
    return false;
  }

  void PrunePersistentHistory() {
    TimePoint oldest_outstanding = TimePoint::max();
    bool has_outstanding = false;
    for (PacketNumberSpace space : kPacketNumberSpaces) {
      const SpaceState& state = spaces_[SpaceIndex(space)];
      if (!state.sent_packets.empty()) {
        const TimePoint sent = state.sent_packets.begin()->second.time_sent;
        if (!has_outstanding || sent < oldest_outstanding) {
          oldest_outstanding = sent;
        }
        has_outstanding = true;
      }
    }

    if (!has_outstanding && lost_records_.empty()) {
      acknowledged_send_times_.clear();
      return;
    }

    TimePoint acknowledged_floor =
        has_outstanding ? oldest_outstanding : TimePoint::max();
    if (!lost_records_.empty() &&
        lost_records_.front().time_sent < acknowledged_floor) {
      acknowledged_floor = lost_records_.front().time_sent;
    }

    acknowledged_send_times_.erase(
        std::remove_if(acknowledged_send_times_.begin(),
                       acknowledged_send_times_.end(),
                       [acknowledged_floor](TimePoint value) {
                         return value < acknowledged_floor;
                       }),
        acknowledged_send_times_.end());

    if (!lost_records_.empty()) {
      const Duration pto = GetPtoBaseDuration(lost_records_.back().space);
      const Duration window = 3 * pto;
      const TimePoint newest = lost_records_.back().time_sent;
      const TimePoint cutoff = SaturatingSubTime(newest, window);
      if (cutoff != TimePoint::min()) {
        lost_records_.erase(
            std::remove_if(lost_records_.begin(), lost_records_.end(),
                           [cutoff](const LostRecord& record) {
                             return record.time_sent < cutoff;
                           }),
            lost_records_.end());
      }
    }
  }

  EndpointRole role_;
  NewRenoCongestionController congestion_;
  std::array<SpaceState, kPacketNumberSpaceCount> spaces_{};

  Duration smoothed_rtt_;
  Duration rttvar_;
  Duration latest_rtt_ = Duration::zero();
  std::optional<Duration> min_rtt_;
  Duration max_ack_delay_;
  bool has_rtt_sample_ = false;

  bool handshake_confirmed_ = false;
  bool anti_amplification_limited_ = false;
  bool peer_completed_address_validation_ = false;
  std::uint32_t pto_count_ = 0;
  std::optional<TimePoint> pto_anchor_;

  std::optional<TimePoint> loss_detection_timer_;
  TimePoint last_now_;

  std::vector<LostRecord> lost_records_;
  std::vector<TimePoint> acknowledged_send_times_;
};

using LossDetection = Rfc9002LossDetection;
using LossDetector = Rfc9002LossDetection;
using Rfc9002Recovery = Rfc9002LossDetection;
using NewReno = NewRenoCongestionController;
using PacketSpace = PacketNumberSpace;

}  // namespace rfc9002

using Rfc9002LossDetection = rfc9002::Rfc9002LossDetection;
using NewRenoCongestionController = rfc9002::NewRenoCongestionController;
using LossDetection = rfc9002::LossDetection;

}  // namespace quic

#endif  // QUIC_RFC9002_LOSS_DETECTION_HPP
