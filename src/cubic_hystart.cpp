#include "rfc_cubic_hystart/cubic_hystart.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace rfc_cubic_hystart {
namespace {

constexpr Nanoseconds kFallbackRtt{1'000'000};

double to_seconds(Nanoseconds value) {
  return static_cast<double>(value.count()) / 1'000'000'000.0;
}

double valid_cwnd_or(double value, double fallback) {
  if (!std::isfinite(value) || value <= 0.0) {
    return fallback;
  }
  return value;
}

}  // namespace

CubicHyStart::CubicHyStart(Config config) {
  reset(config);
}

void CubicHyStart::reset() {
  reset(config_);
}

void CubicHyStart::reset(const Config& config) {
  config_ = config;
  config_.minimum_cwnd_segments =
      valid_cwnd_or(config_.minimum_cwnd_segments, 2.0);
  config_.initial_cwnd_segments = valid_cwnd_or(
      config_.initial_cwnd_segments, config_.minimum_cwnd_segments);
  if (std::isnan(config_.initial_ssthresh_segments) ||
      config_.initial_ssthresh_segments <= 0.0) {
    config_.initial_ssthresh_segments =
        std::numeric_limits<double>::infinity();
  }

  cwnd_segments_ = std::max(config_.initial_cwnd_segments,
                            config_.minimum_cwnd_segments);
  ssthresh_segments_ = config_.initial_ssthresh_segments;
  cwnd_epoch_segments_ = cwnd_segments_;
  w_max_segments_ = 0.0;
  k_seconds_ = 0.0;
  phase_ = Phase::SlowStart;

  has_w_max_ = false;
  epoch_active_ = false;
  epoch_start_ = Nanoseconds::zero();
  excluded_idle_ = Nanoseconds::zero();

  app_limited_ = false;
  app_limited_start_ = Nanoseconds::zero();

  last_rtt_ = Nanoseconds::zero();
  has_last_rtt_ = false;

  in_recovery_ = false;
  recover_sequence_ = 0;
  last_region_ = WindowRegion::TcpFriendly;

  has_last_round_min_rtt_ = false;
  last_round_min_rtt_ = Nanoseconds::zero();
  current_round_min_rtt_ = Nanoseconds::max();
  current_round_rtt_samples_ = 0;

  has_css_baseline_ = false;
  css_baseline_min_rtt_ = Nanoseconds::zero();
  css_rounds_ = 0;
}

void CubicHyStart::set_cwnd(double cwnd_segments) {
  cwnd_segments_ = std::max(
      config_.minimum_cwnd_segments,
      valid_cwnd_or(cwnd_segments, config_.minimum_cwnd_segments));
}

void CubicHyStart::set_ssthresh(double ssthresh_segments) {
  if (std::isnan(ssthresh_segments) || ssthresh_segments <= 0.0) {
    ssthresh_segments_ = std::numeric_limits<double>::infinity();
    return;
  }
  ssthresh_segments_ = ssthresh_segments;
}

double CubicHyStart::elapsed_seconds(Nanoseconds now) const {
  if (!epoch_active_) {
    return 0.0;
  }

  Nanoseconds excluded = excluded_idle_;
  if (app_limited_) {
    Nanoseconds idle_start = std::max(app_limited_start_, epoch_start_);
    if (now > idle_start) {
      excluded += now - idle_start;
    }
  }

  if (now <= epoch_start_) {
    return 0.0;
  }
  const Nanoseconds wall_elapsed = now - epoch_start_;
  if (wall_elapsed <= excluded) {
    return 0.0;
  }
  return to_seconds(wall_elapsed - excluded);
}

Nanoseconds CubicHyStart::effective_rtt(Nanoseconds rtt) const {
  if (rtt > Nanoseconds::zero()) {
    return rtt;
  }
  if (has_last_rtt_) {
    return last_rtt_;
  }
  return kFallbackRtt;
}

TargetView CubicHyStart::targets(Nanoseconds now, Nanoseconds rtt) const {
  TargetView view;
  view.elapsed_seconds = elapsed_seconds(now);
  view.k_seconds = k_seconds_;
  const double rtt_seconds = to_seconds(effective_rtt(rtt));
  const double w_max = has_w_max_ ? w_max_segments_ : cwnd_segments_;

  view.w_estimate_segments =
      cwnd_epoch_segments_ +
      kCubicAlpha * (view.elapsed_seconds / rtt_seconds);

  const double target_time = view.elapsed_seconds + rtt_seconds;
  const double offset = target_time - k_seconds_;
  view.w_cubic_segments =
      kCubicC * offset * offset * offset + w_max;

  const double current_offset = view.elapsed_seconds - k_seconds_;
  view.w_cubic_current_segments =
      kCubicC * current_offset * current_offset * current_offset + w_max;

  view.bounded_cubic_target_segments =
      std::clamp(view.w_cubic_segments, cwnd_segments_,
                 1.5 * cwnd_segments_);

  if (view.w_cubic_current_segments < view.w_estimate_segments) {
    view.selected_segments = view.w_estimate_segments;
    view.region = WindowRegion::TcpFriendly;
  } else {
    view.selected_segments = view.bounded_cubic_target_segments;
    view.region = view.w_cubic_current_segments < w_max
                      ? WindowRegion::Concave
                      : WindowRegion::Convex;
  }
  return view;
}

void CubicHyStart::restart_epoch(Nanoseconds now) {
  epoch_active_ = true;
  epoch_start_ = now;
  excluded_idle_ = Nanoseconds::zero();
  if (app_limited_) {
    app_limited_start_ = now;
  }
}

void CubicHyStart::enter_congestion_avoidance(Nanoseconds now) {
  phase_ = Phase::CongestionAvoidance;
  ssthresh_segments_ = cwnd_segments_;
  cwnd_epoch_segments_ = cwnd_segments_;
  w_max_segments_ = cwnd_segments_;
  has_w_max_ = true;
  k_seconds_ = 0.0;
  restart_epoch(now);
  has_css_baseline_ = false;
  css_baseline_min_rtt_ = Nanoseconds::zero();
  css_rounds_ = 0;
  clear_hystart_round();
}

void CubicHyStart::clear_hystart_round() {
  current_round_min_rtt_ = Nanoseconds::max();
  current_round_rtt_samples_ = 0;
}

void CubicHyStart::clear_hystart_state() {
  has_last_round_min_rtt_ = false;
  last_round_min_rtt_ = Nanoseconds::zero();
  has_css_baseline_ = false;
  css_baseline_min_rtt_ = Nanoseconds::zero();
  css_rounds_ = 0;
  clear_hystart_round();
}

void CubicHyStart::enter_css(Nanoseconds current_round_min_rtt) {
  phase_ = Phase::ConservativeSlowStart;
  has_css_baseline_ = true;
  css_baseline_min_rtt_ = current_round_min_rtt;
  css_rounds_ = 1;
}

void CubicHyStart::leave_css_for_slow_start() {
  phase_ = Phase::SlowStart;
  has_css_baseline_ = false;
  css_baseline_min_rtt_ = Nanoseconds::zero();
  css_rounds_ = 0;
}

Nanoseconds CubicHyStart::rtt_threshold(
    Nanoseconds last_round_min_rtt) const {
  std::int64_t threshold_ns =
      last_round_min_rtt.count() / kHystartRttDivisor;
  threshold_ns = std::clamp(threshold_ns, kHystartMinRttThresholdNs,
                            kHystartMaxRttThresholdNs);
  return Nanoseconds{threshold_ns};
}

void CubicHyStart::finish_hystart_round(Nanoseconds now,
                                        AckOutcome& outcome) {
  outcome.round_completed = true;
  const Nanoseconds current = current_round_min_rtt_;

  if (has_last_round_min_rtt_) {
    if (phase_ == Phase::SlowStart) {
      const Nanoseconds threshold = rtt_threshold(last_round_min_rtt_);
      if (current >= last_round_min_rtt_ + threshold) {
        enter_css(current);
      }
    } else if (phase_ == Phase::ConservativeSlowStart) {
      if (has_css_baseline_ && current < css_baseline_min_rtt_) {
        leave_css_for_slow_start();
      } else {
        ++css_rounds_;
        if (css_rounds_ >= kCssRounds) {
          enter_congestion_avoidance(now);
        }
      }
    }
  }

  last_round_min_rtt_ = current;
  has_last_round_min_rtt_ = true;
  clear_hystart_round();
}

void CubicHyStart::sample_hystart_rtt(Nanoseconds now, Nanoseconds rtt,
                                      AckOutcome& outcome) {
  if (!config_.enable_hystart_plus_plus ||
      (phase_ != Phase::SlowStart &&
       phase_ != Phase::ConservativeSlowStart) ||
      rtt <= Nanoseconds::zero()) {
    return;
  }

  current_round_min_rtt_ = std::min(current_round_min_rtt_, rtt);
  ++current_round_rtt_samples_;
  if (static_cast<std::int64_t>(current_round_rtt_samples_) >=
      kHystartRttSamples) {
    finish_hystart_round(now, outcome);
  }
}

AckOutcome CubicHyStart::on_ack(const AckEvent& event) {
  AckOutcome outcome;
  outcome.cwnd_before_segments = cwnd_segments_;
  const Phase phase_before = phase_;

  if (event.app_limited != app_limited_) {
    set_app_limited(event.now, event.app_limited);
  }
  if (event.rtt > Nanoseconds::zero()) {
    last_rtt_ = event.rtt;
    has_last_rtt_ = true;
  }

  if (in_recovery_) {
    if (event.ack_sequence >= recover_sequence_) {
      in_recovery_ = false;
      outcome.recovery_exited = true;
    } else {
      outcome.cwnd_after_segments = cwnd_segments_;
      outcome.phase = phase_;
      return outcome;
    }
  }

  const double acked_segments = std::max(0.0, event.acked_segments);
  if (acked_segments <= 0.0) {
    outcome.cwnd_after_segments = cwnd_segments_;
    outcome.phase = phase_;
    return outcome;
  }

  if (phase_ == Phase::SlowStart) {
    cwnd_segments_ += acked_segments;
    if (cwnd_segments_ >= ssthresh_segments_) {
      enter_congestion_avoidance(event.now);
    } else {
      sample_hystart_rtt(event.now, event.rtt, outcome);
    }
  } else if (phase_ == Phase::ConservativeSlowStart) {
    cwnd_segments_ +=
        acked_segments / static_cast<double>(kCssGrowthDivisor);
    sample_hystart_rtt(event.now, event.rtt, outcome);
  } else {
    const TargetView view = targets(event.now, event.rtt);
    last_region_ = view.region;
    const double bounded_target =
        std::max(view.selected_segments, cwnd_segments_);
    cwnd_segments_ +=
        ((bounded_target - cwnd_segments_) / cwnd_segments_) * acked_segments;
  }

  outcome.phase_changed = phase_ != phase_before;
  outcome.cwnd_after_segments = cwnd_segments_;
  outcome.phase = phase_;
  return outcome;
}

CongestionOutcome CubicHyStart::on_congestion(
    const CongestionEvent& event) {
  CongestionOutcome outcome;
  outcome.cwnd_before_segments = cwnd_segments_;
  outcome.recover_sequence = recover_sequence_;

  if (in_recovery_ && event.recover_sequence <= recover_sequence_) {
    outcome.duplicate_in_recovery = true;
    outcome.cwnd_after_segments = cwnd_segments_;
    outcome.ssthresh_segments = ssthresh_segments_;
    outcome.w_max_segments = w_max_segments_;
    return outcome;
  }

  const double previous_cwnd = cwnd_segments_;
  if (!has_w_max_) {
    w_max_segments_ = previous_cwnd;
    has_w_max_ = true;
  } else if (config_.enable_fast_convergence &&
             previous_cwnd < w_max_segments_) {
    w_max_segments_ =
        previous_cwnd * (1.0 + kCubicBeta) / 2.0;
    outcome.fast_convergence = true;
  } else {
    w_max_segments_ = previous_cwnd;
  }

  cwnd_segments_ =
      std::max(config_.minimum_cwnd_segments, previous_cwnd * kCubicBeta);
  ssthresh_segments_ = cwnd_segments_;
  cwnd_epoch_segments_ = cwnd_segments_;
  k_seconds_ = std::cbrt(
      std::max(0.0, w_max_segments_ * (1.0 - kCubicBeta) / kCubicC));
  phase_ = Phase::CongestionAvoidance;
  in_recovery_ = true;
  recover_sequence_ = event.recover_sequence;
  restart_epoch(event.now);
  clear_hystart_state();

  outcome.reduced = true;
  outcome.cwnd_after_segments = cwnd_segments_;
  outcome.ssthresh_segments = ssthresh_segments_;
  outcome.w_max_segments = w_max_segments_;
  outcome.recover_sequence = recover_sequence_;
  return outcome;
}

void CubicHyStart::set_app_limited(Nanoseconds now, bool app_limited) {
  if (app_limited == app_limited_) {
    return;
  }

  if (app_limited) {
    app_limited_ = true;
    app_limited_start_ = now;
    if (epoch_active_ && app_limited_start_ < epoch_start_) {
      app_limited_start_ = epoch_start_;
    }
    return;
  }

  if (epoch_active_) {
    const Nanoseconds idle_start =
        std::max(app_limited_start_, epoch_start_);
    if (now > idle_start) {
      excluded_idle_ += now - idle_start;
    }
  }
  app_limited_ = false;
}

StateSnapshot CubicHyStart::snapshot(Nanoseconds now) const {
  StateSnapshot state;
  state.cwnd_segments = cwnd_segments_;
  state.ssthresh_segments = ssthresh_segments_;
  state.cwnd_epoch_segments = cwnd_epoch_segments_;
  state.w_max_segments = w_max_segments_;
  state.k_seconds = k_seconds_;
  state.elapsed_seconds = elapsed_seconds(now);
  state.phase = phase_;
  state.has_w_max = has_w_max_;
  state.epoch_active = epoch_active_;
  state.in_recovery = in_recovery_;
  state.recover_sequence = recover_sequence_;
  state.app_limited = app_limited_;
  state.css_rounds = css_rounds_;
  state.current_round_rtt_samples = current_round_rtt_samples_;
  state.has_last_round_min_rtt = has_last_round_min_rtt_;
  state.last_round_min_rtt = last_round_min_rtt_;
  state.has_css_baseline = has_css_baseline_;
  state.css_baseline_min_rtt = css_baseline_min_rtt_;
  state.last_region = last_region_;
  return state;
}

double CubicHyStart::cwnd_segments() const noexcept {
  return cwnd_segments_;
}

double CubicHyStart::ssthresh_segments() const noexcept {
  return ssthresh_segments_;
}

double CubicHyStart::w_max_segments() const noexcept {
  return w_max_segments_;
}

Phase CubicHyStart::phase() const noexcept {
  return phase_;
}

bool CubicHyStart::in_recovery() const noexcept {
  return in_recovery_;
}

std::uint64_t CubicHyStart::recover_sequence() const noexcept {
  return recover_sequence_;
}

bool CubicHyStart::app_limited() const noexcept {
  return app_limited_;
}

}  // namespace rfc_cubic_hystart
