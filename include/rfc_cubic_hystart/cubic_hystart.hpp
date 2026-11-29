#ifndef RFC_CUBIC_HYSTART_CUBIC_HYSTART_HPP
#define RFC_CUBIC_HYSTART_CUBIC_HYSTART_HPP

#include <chrono>
#include <cstdint>
#include <limits>

namespace rfc_cubic_hystart {

using Nanoseconds = std::chrono::nanoseconds;

inline constexpr double kCubicC = 0.4;
inline constexpr double kCubicBeta = 0.7;
inline constexpr double kCubicAlpha =
    3.0 * (1.0 - kCubicBeta) / (1.0 + kCubicBeta);

inline constexpr std::int64_t kHystartRttSamples = 8;
inline constexpr std::int64_t kHystartMinRttThresholdNs = 4'000'000;
inline constexpr std::int64_t kHystartMaxRttThresholdNs = 16'000'000;
inline constexpr std::int64_t kHystartRttDivisor = 8;
inline constexpr std::int64_t kCssGrowthDivisor = 4;
inline constexpr int kCssRounds = 5;

enum class Phase : std::uint8_t {
  SlowStart,
  ConservativeSlowStart,
  CongestionAvoidance,
};

enum class CongestionTrigger : std::uint8_t {
  Loss,
  Ecn,
};

enum class WindowRegion : std::uint8_t {
  TcpFriendly,
  Concave,
  Convex,
};

struct Config {
  double initial_cwnd_segments = 10.0;
  double initial_ssthresh_segments =
      std::numeric_limits<double>::infinity();
  double minimum_cwnd_segments = 2.0;
  bool enable_fast_convergence = true;
  bool enable_hystart_plus_plus = true;
};

struct AckEvent {
  Nanoseconds now{};
  Nanoseconds rtt{};
  double acked_segments = 1.0;
  std::uint64_t ack_sequence = 0;
  bool app_limited = false;
};

struct CongestionEvent {
  Nanoseconds now{};
  CongestionTrigger trigger = CongestionTrigger::Loss;
  std::uint64_t recover_sequence = 0;
};

struct TargetView {
  double w_cubic_current_segments = 0.0;
  double w_cubic_segments = 0.0;
  double w_estimate_segments = 0.0;
  double bounded_cubic_target_segments = 0.0;
  double selected_segments = 0.0;
  double k_seconds = 0.0;
  double elapsed_seconds = 0.0;
  WindowRegion region = WindowRegion::TcpFriendly;
};

struct AckOutcome {
  bool recovery_exited = false;
  bool phase_changed = false;
  bool round_completed = false;
  double cwnd_before_segments = 0.0;
  double cwnd_after_segments = 0.0;
  Phase phase = Phase::SlowStart;
};

struct CongestionOutcome {
  bool reduced = false;
  bool duplicate_in_recovery = false;
  bool fast_convergence = false;
  double cwnd_before_segments = 0.0;
  double cwnd_after_segments = 0.0;
  double ssthresh_segments = 0.0;
  double w_max_segments = 0.0;
  std::uint64_t recover_sequence = 0;
};

struct StateSnapshot {
  double cwnd_segments = 0.0;
  double ssthresh_segments = 0.0;
  double cwnd_epoch_segments = 0.0;
  double w_max_segments = 0.0;
  double k_seconds = 0.0;
  double elapsed_seconds = 0.0;
  Phase phase = Phase::SlowStart;
  bool has_w_max = false;
  bool epoch_active = false;
  bool in_recovery = false;
  std::uint64_t recover_sequence = 0;
  bool app_limited = false;
  int css_rounds = 0;
  int current_round_rtt_samples = 0;
  bool has_last_round_min_rtt = false;
  Nanoseconds last_round_min_rtt{};
  bool has_css_baseline = false;
  Nanoseconds css_baseline_min_rtt{};
  WindowRegion last_region = WindowRegion::TcpFriendly;
};

class CubicHyStart {
 public:
  explicit CubicHyStart(Config config = {});

  void reset();
  void reset(const Config& config);

  void set_cwnd(double cwnd_segments);
  void set_ssthresh(double ssthresh_segments);

  AckOutcome on_ack(const AckEvent& event);
  CongestionOutcome on_congestion(const CongestionEvent& event);

  void set_app_limited(Nanoseconds now, bool app_limited);

  TargetView targets(Nanoseconds now, Nanoseconds rtt) const;
  StateSnapshot snapshot(Nanoseconds now) const;

  double cwnd_segments() const noexcept;
  double ssthresh_segments() const noexcept;
  double w_max_segments() const noexcept;
  Phase phase() const noexcept;
  bool in_recovery() const noexcept;
  std::uint64_t recover_sequence() const noexcept;
  bool app_limited() const noexcept;

 private:
  double elapsed_seconds(Nanoseconds now) const;
  Nanoseconds effective_rtt(Nanoseconds rtt) const;
  Nanoseconds rtt_threshold(Nanoseconds last_round_min_rtt) const;

  void restart_epoch(Nanoseconds now);
  void enter_congestion_avoidance(Nanoseconds now);
  void enter_css(Nanoseconds current_round_min_rtt);
  void leave_css_for_slow_start();
  void sample_hystart_rtt(Nanoseconds now, Nanoseconds rtt,
                          AckOutcome& outcome);
  void finish_hystart_round(Nanoseconds now, AckOutcome& outcome);
  void clear_hystart_round();
  void clear_hystart_state();

  Config config_{};
  double cwnd_segments_ = 0.0;
  double ssthresh_segments_ = 0.0;
  double cwnd_epoch_segments_ = 0.0;
  double w_max_segments_ = 0.0;
  double k_seconds_ = 0.0;
  Phase phase_ = Phase::SlowStart;

  bool has_w_max_ = false;
  bool epoch_active_ = false;
  Nanoseconds epoch_start_{};
  Nanoseconds excluded_idle_{};

  bool app_limited_ = false;
  Nanoseconds app_limited_start_{};

  Nanoseconds last_rtt_{};
  bool has_last_rtt_ = false;

  bool in_recovery_ = false;
  std::uint64_t recover_sequence_ = 0;

  WindowRegion last_region_ = WindowRegion::TcpFriendly;

  bool has_last_round_min_rtt_ = false;
  Nanoseconds last_round_min_rtt_{};
  Nanoseconds current_round_min_rtt_{};
  int current_round_rtt_samples_ = 0;

  bool has_css_baseline_ = false;
  Nanoseconds css_baseline_min_rtt_{};
  int css_rounds_ = 0;
};

}  // namespace rfc_cubic_hystart

#endif  // RFC_CUBIC_HYSTART_CUBIC_HYSTART_HPP
