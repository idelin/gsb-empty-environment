#ifndef PTP_BMCA_HPP
#define PTP_BMCA_HPP

#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <map>
#include <optional>
#include <utility>
#include <vector>

#include "ptp/dataset_comparison.hpp"
#include "ptp/types.hpp"

namespace ptp {

/// Caller-supplied monotonic time in nanoseconds. Keeping time explicit makes
/// the BMCA fully deterministic and trivially testable.
using TimePointNs = std::uint64_t;

inline constexpr std::size_t kNoPort =
    std::numeric_limits<std::size_t>::max();

/// Default data set of the local clock (IEEE 1588-2019 clause 8.2.1).
struct DefaultDS {
  ClockIdentity clockIdentity{};
  std::uint16_t numberPorts{1U};
  ClockQuality clockQuality{};
  std::uint8_t priority1{128U};
  std::uint8_t priority2{128U};
};

/// Parent data set (IEEE 1588-2019 clause 8.2.2). When the local clock is the
/// grandmaster, grandmasterIdentity equals defaultDS.clockIdentity.
struct ParentDS {
  PortIdentity parentPortIdentity{};
  ClockIdentity grandmasterIdentity{};
  ClockQuality grandmasterClockQuality{};
  std::uint8_t grandmasterPriority1{128U};
  std::uint8_t grandmasterPriority2{128U};
};

/// Current data set (IEEE 1588-2019 clause 8.2.3).
struct CurrentDS {
  std::uint16_t stepsRemoved{0U};
  std::int64_t offsetFromMasterNs{0};
};

struct PortConfig {
  std::uint16_t portNumber{1U};
};

/// Tunable timers and qualification limits.
///
/// A foreign master becomes qualified only after `foreignMasterThreshold`
/// Announce messages from the same sender have been observed inside
/// `foreignMasterWindowNs`. A record that has not been refreshed within
/// `announceReceiptTimeoutNs` is treated as lost. A zero
/// `announceReceiptTimeoutNs` disables receipt-timeout ageing.
struct BmcaConfig {
  std::uint64_t foreignMasterWindowNs{4'000'000'000ULL};
  std::uint64_t announceReceiptTimeoutNs{3'000'000'000ULL};
  std::uint32_t foreignMasterThreshold{2U};
  std::uint16_t maxStepsRemoved{255U};
  bool requireCalibration{false};
  bool allowPreMaster{false};
  std::uint64_t preMasterDelayNs{0ULL};
};

/// Outcome of accepting an Announce message.
enum class AnnounceAcceptance {
  REJECTED_UNKNOWN_PORT,
  REJECTED_LOOPBACK,
  REJECTED_STEPS_REMOVED,
  ACCEPTED_PENDING,
  ACCEPTED_QUALIFIED
};

inline const char* to_string(AnnounceAcceptance acceptance) {
  switch (acceptance) {
    case AnnounceAcceptance::REJECTED_UNKNOWN_PORT:
      return "REJECTED_UNKNOWN_PORT";
    case AnnounceAcceptance::REJECTED_LOOPBACK:
      return "REJECTED_LOOPBACK";
    case AnnounceAcceptance::REJECTED_STEPS_REMOVED:
      return "REJECTED_STEPS_REMOVED";
    case AnnounceAcceptance::ACCEPTED_PENDING:
      return "ACCEPTED_PENDING";
    case AnnounceAcceptance::ACCEPTED_QUALIFIED:
      return "ACCEPTED_QUALIFIED";
  }
  return "UNKNOWN";
}

/// Recommended-state branch labels from the IEEE 1588 state decision algorithm.
///
///   M1  local clock wins, clockClass <= 127 -> all ports MASTER
///   M2  local clock wins, clockClass >  127 -> all ports MASTER
///   M3  foreign clock wins but clockClass <= 127 forbids SLAVE -> all MASTER
///   P1  SLAVE elected, a redundant same-GM path is PASSIVE
///   P2  SLAVE elected, a master-only foreign clock is PASSIVE
///   S1  SLAVE elected, no PASSIVE port required
enum class StateDecisionBranch { M1, M2, M3, P1, P2, S1 };

inline const char* to_string(StateDecisionBranch branch) {
  switch (branch) {
    case StateDecisionBranch::M1:
      return "M1";
    case StateDecisionBranch::M2:
      return "M2";
    case StateDecisionBranch::M3:
      return "M3";
    case StateDecisionBranch::P1:
      return "P1";
    case StateDecisionBranch::P2:
      return "P2";
    case StateDecisionBranch::S1:
      return "S1";
  }
  return "UNKNOWN";
}

/// Inputs of the pure state decision algorithm. `local` is D0 expressed as an
/// Announce-shaped dataset with stepsRemoved == 0.
struct StateDecisionInput {
  AnnounceDataset local{};
  std::optional<AnnounceDataset> eBest{};
  std::vector<std::optional<AnnounceDataset>> eRbest{};
};

struct StateDecisionResult {
  StateDecisionBranch branch{StateDecisionBranch::M2};
  std::vector<PortState> states{};
  std::size_t eBestPortIndex{kNoPort};
  std::size_t slavePortIndex{kNoPort};
  bool slaveSelected{false};
};

/// Run the state decision algorithm without any I/O or timers.
StateDecisionResult run_state_decision(const StateDecisionInput& input);

struct PortDecision {
  std::uint16_t portNumber{0U};
  PortState state{PortState::INITIALIZING};
  std::optional<AnnounceDataset> eRbest{};
  bool hasComparisonWithBest{false};
  DatasetComparisonResult comparisonWithBest{
      DatasetComparisonResult::ERROR};
};

/// Snapshot produced by BoundaryClock::update().
struct BmcaResult {
  bool changed{false};
  bool slaveChanged{false};
  StateDecisionBranch branch{StateDecisionBranch::M2};
  std::optional<AnnounceDataset> eBest{};
  std::size_t eBestPortIndex{kNoPort};
  std::size_t slavePortIndex{kNoPort};
  bool slaveSelected{false};
  std::vector<PortDecision> ports{};
  ParentDS parent{};
  CurrentDS current{};
};

/// Multi-port IEEE 1588 boundary-clock BMCA and state machine.
///
/// The class is deliberately single-threaded and dependency free. Feed it
/// Announce messages with receive_announce(), then call update() whenever the
/// caller wants the recommendation recomputed (typically on every Announce,
/// on a timer tick, or on receipt timeout).
class BoundaryClock {
 public:
  BoundaryClock(DefaultDS defaultDs, std::vector<PortConfig> ports,
                BmcaConfig config = BmcaConfig{});

  /// Put all ports into LISTENING and clear the last recommendation.
  void initialize(TimePointNs now);

  /// Feed one received Announce. The receiver identity is derived from the
  /// ingress port and overrides any value carried in `announce`.
  AnnounceAcceptance receive_announce(std::uint16_t portNumber,
                                      const AnnounceDataset& announce,
                                      TimePointNs now);

  /// Recompute E_rbest per port, E_best, the recommended states, parentDS and
  /// currentDS. Returns the new snapshot.
  const BmcaResult& update(TimePointNs now);

  /// Timer-only tick; identical to update().
  const BmcaResult& tick(TimePointNs now) { return update(now); }

  const DefaultDS& default_ds() const { return default_; }
  const ParentDS& parent_ds() const { return parent_; }
  const CurrentDS& current_ds() const { return current_; }
  const BmcaConfig& config() const { return config_; }
  const BmcaResult& last_result() const { return result_; }

  std::size_t port_count() const { return ports_.size(); }
  bool is_valid() const { return valid_; }

  PortState port_state(std::uint16_t portNumber) const;
  std::optional<AnnounceDataset> port_best(std::uint16_t portNumber) const;
  std::optional<AnnounceDataset> best_foreign() const { return result_.eBest; }
  std::optional<AnnounceDataset> e_best() const { return result_.eBest; }
  std::optional<AnnounceDataset> e_rbest(std::uint16_t portNumber) const {
    return port_best(portNumber);
  }

  /// The Announce a MASTER port should transmit. Empty for any other state,
  /// and also empty when the cascaded stepsRemoved would reach the limit.
  std::optional<AnnounceDataset> outgoing_announce(
      std::uint16_t portNumber) const;

  std::vector<std::pair<std::uint16_t, AnnounceDataset>> master_announces()
      const;

  /// Marks a slave port as calibrated so it can leave UNCALIBRATED.
  void mark_calibrated(std::uint16_t portNumber);

 private:
  struct ForeignMasterRecord {
    AnnounceDataset dataset{};
    std::deque<TimePointNs> arrivals{};
    TimePointNs lastSeen{0U};
  };

  struct PortRuntime {
    std::uint16_t portNumber{0U};
    std::map<PortIdentity, ForeignMasterRecord> records{};
    PortState state{PortState::INITIALIZING};
    bool calibrated{false};
    bool hasBeenMaster{false};
    std::optional<TimePointNs> preMasterSince{};
  };

  std::size_t port_index(std::uint16_t portNumber) const;
  AnnounceDataset local_dataset() const;
  void prune_records(PortRuntime& port, TimePointNs now) const;
  bool record_is_qualified(const ForeignMasterRecord& record,
                           TimePointNs now) const;
  void apply_state(PortRuntime& port, PortState recommended, TimePointNs now,
                   bool& changed);

  DefaultDS default_{};
  BmcaConfig config_{};
  std::vector<PortRuntime> ports_{};
  bool valid_{true};
  ParentDS parent_{};
  CurrentDS current_{};
  BmcaResult result_{};
  std::size_t previousSlaveIndex_{kNoPort};
  std::optional<AnnounceDataset> previousBest_{};
  StateDecisionBranch previousBranch_{StateDecisionBranch::M2};
};

/// Common short names for the boundary-clock engine.
using Bmca = BoundaryClock;
using BoundaryClockEngine = BoundaryClock;

}  // namespace ptp

#endif  // PTP_BMCA_HPP
