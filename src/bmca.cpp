#include "ptp/bmca.hpp"

#include <utility>

namespace ptp {
namespace {

bool parent_equal(const ParentDS& a, const ParentDS& b) {
  return a.parentPortIdentity == b.parentPortIdentity &&
         a.grandmasterIdentity == b.grandmasterIdentity &&
         a.grandmasterClockQuality == b.grandmasterClockQuality &&
         a.grandmasterPriority1 == b.grandmasterPriority1 &&
         a.grandmasterPriority2 == b.grandmasterPriority2;
}

bool optional_dataset_equal(const std::optional<AnnounceDataset>& a,
                            const std::optional<AnnounceDataset>& b) {
  if (a.has_value() != b.has_value()) {
    return false;
  }
  return !a.has_value() || *a == *b;
}

/// A foreign clock that is itself the grandmaster and is master-only
/// (clockClass <= 127) can never become a slave. A MASTER port facing such a
/// clock would create a two-master link, so it must be PASSIVE instead.
bool is_master_only_source(const AnnounceDataset& dataset) {
  return dataset.grandmasterClockQuality.clockClass <= 127U &&
         dataset.senderPortIdentity.clockIdentity ==
             dataset.grandmasterIdentity;
}

}  // namespace

StateDecisionResult run_state_decision(const StateDecisionInput& input) {
  StateDecisionResult out{};
  const std::size_t portCount = input.eRbest.size();
  out.states.assign(portCount, PortState::LISTENING);

  const std::uint8_t localClass =
      input.local.grandmasterClockQuality.clockClass;

  bool localWins = true;
  if (input.eBest.has_value()) {
    const DatasetComparisonResult cmp =
        compare_datasets(input.local, *input.eBest);
    localWins = !b_is_better(cmp);
  }

  if (localWins) {
    out.branch = (localClass <= 127U) ? StateDecisionBranch::M1
                                      : StateDecisionBranch::M2;
    for (PortState& state : out.states) {
      state = PortState::MASTER;
    }
    return out;
  }

  // A clock with clockClass <= 127 is only permitted to be a master. Even if a
  // better foreign clock exists, no local port may enter SLAVE.
  if (localClass <= 127U) {
    out.branch = StateDecisionBranch::M3;
    for (PortState& state : out.states) {
      state = PortState::MASTER;
    }
    return out;
  }

  // Locate the port that supplied E_best.
  std::size_t bestIndex = kNoPort;
  for (std::size_t i = 0; i < portCount; ++i) {
    if (!input.eRbest[i].has_value()) {
      continue;
    }
    if (compare_datasets(*input.eRbest[i], *input.eBest) ==
        DatasetComparisonResult::ERROR) {
      bestIndex = i;
      break;
    }
  }
  if (bestIndex == kNoPort) {
    for (std::size_t i = 0; i < portCount; ++i) {
      if (!input.eRbest[i].has_value()) {
        continue;
      }
      if (bestIndex == kNoPort ||
          dataset_a_is_better(*input.eRbest[i],
                              *input.eRbest[bestIndex])) {
        bestIndex = i;
      }
    }
  }

  out.eBestPortIndex = bestIndex;
  out.slavePortIndex = bestIndex;
  out.slaveSelected = bestIndex != kNoPort;

  if (bestIndex == kNoPort) {
    // Defensive fallback: E_best was supplied but cannot be associated with a
    // port. Keep the local clock as grandmaster rather than forming two slaves.
    out.branch = StateDecisionBranch::M3;
    for (PortState& state : out.states) {
      state = PortState::MASTER;
    }
    out.slaveSelected = false;
    out.slavePortIndex = kNoPort;
    return out;
  }

  bool topologyPassive = false;
  bool masterOnlyPassive = false;
  for (std::size_t i = 0; i < portCount; ++i) {
    if (i == bestIndex) {
      out.states[i] = PortState::SLAVE;
      continue;
    }
    if (!input.eRbest[i].has_value()) {
      out.states[i] = PortState::MASTER;
      continue;
    }

    const AnnounceDataset& portBest = *input.eRbest[i];
    if (portBest.grandmasterIdentity ==
        input.eBest->grandmasterIdentity) {
      // Same grandmaster. A path that is at most one hop longer is a
      // redundant route to E_best and must be blocked to keep the tree
      // loop free. A path two or more hops longer is a distinct downstream
      // branch that this clock serves as master.
      const std::uint32_t portSteps = portBest.stepsRemoved;
      const std::uint32_t bestSteps = input.eBest->stepsRemoved;
      if (portSteps <= bestSteps + 1U) {
        out.states[i] = PortState::PASSIVE;
        topologyPassive = true;
      } else {
        out.states[i] = PortState::MASTER;
      }
      continue;
    }

    const DatasetComparisonResult cmp =
        compare_datasets(portBest, *input.eBest);
    if (cmp == DatasetComparisonResult::ERROR) {
      // Duplicate of E_best on another port.
      out.states[i] = PortState::PASSIVE;
      topologyPassive = true;
      continue;
    }
    if (b_is_better(cmp)) {
      // E_best is plainly better than this different-GM dataset. A distinct,
      // farther branch may be mastered, unless the neighbour is master-only.
      if (is_master_only_source(portBest)) {
        out.states[i] = PortState::PASSIVE;
        masterOnlyPassive = true;
      } else {
        out.states[i] = PortState::MASTER;
      }
      continue;
    }

    // This port claims a better different-GM dataset; never create a second
    // slave in one BMCA run.
    if (a_is_better(cmp)) {
      out.states[i] = PortState::PASSIVE;
      topologyPassive = true;
      continue;
    }
    out.states[i] = PortState::MASTER;
  }

  if (topologyPassive) {
    out.branch = StateDecisionBranch::P1;
  } else if (masterOnlyPassive) {
    out.branch = StateDecisionBranch::P2;
  } else {
    out.branch = StateDecisionBranch::S1;
  }
  return out;
}

BoundaryClock::BoundaryClock(DefaultDS defaultDs, std::vector<PortConfig> ports,
                             BmcaConfig config)
    : default_(defaultDs), config_(config) {
  ports_.reserve(ports.size());
  for (const PortConfig& port : ports) {
    PortRuntime runtime{};
    runtime.portNumber = port.portNumber;
    runtime.state = PortState::INITIALIZING;
    ports_.push_back(runtime);
  }

  valid_ = !ports_.empty();
  for (std::size_t i = 0; valid_ && i < ports_.size(); ++i) {
    for (std::size_t j = i + 1U; j < ports_.size(); ++j) {
      if (ports_[i].portNumber == ports_[j].portNumber) {
        valid_ = false;
        break;
      }
    }
  }

  if (!valid_) {
    for (PortRuntime& port : ports_) {
      port.state = PortState::FAULTY;
    }
  }
}

void BoundaryClock::initialize(TimePointNs now) {
  static_cast<void>(now);
  for (PortRuntime& port : ports_) {
    port.state = valid_ ? PortState::LISTENING : PortState::FAULTY;
    port.calibrated = false;
    port.hasBeenMaster = false;
    port.preMasterSince.reset();
    port.records.clear();
  }

  parent_.parentPortIdentity = PortIdentity{default_.clockIdentity, 0U};
  parent_.grandmasterIdentity = default_.clockIdentity;
  parent_.grandmasterClockQuality = default_.clockQuality;
  parent_.grandmasterPriority1 = default_.priority1;
  parent_.grandmasterPriority2 = default_.priority2;
  current_ = CurrentDS{};

  result_ = BmcaResult{};
  result_.changed = true;
  result_.branch = default_.clockQuality.clockClass <= 127U
                       ? StateDecisionBranch::M1
                       : StateDecisionBranch::M2;
  result_.parent = parent_;
  result_.current = current_;
  result_.ports.resize(ports_.size());
  for (std::size_t i = 0; i < ports_.size(); ++i) {
    result_.ports[i].portNumber = ports_[i].portNumber;
    result_.ports[i].state = ports_[i].state;
  }

  previousSlaveIndex_ = kNoPort;
  previousBest_.reset();
  previousBranch_ = result_.branch;
}

std::size_t BoundaryClock::port_index(std::uint16_t portNumber) const {
  for (std::size_t i = 0; i < ports_.size(); ++i) {
    if (ports_[i].portNumber == portNumber) {
      return i;
    }
  }
  return kNoPort;
}

AnnounceDataset BoundaryClock::local_dataset() const {
  AnnounceDataset dataset{};
  dataset.grandmasterPriority1 = default_.priority1;
  dataset.grandmasterClockQuality = default_.clockQuality;
  dataset.grandmasterPriority2 = default_.priority2;
  dataset.grandmasterIdentity = default_.clockIdentity;
  dataset.stepsRemoved = 0U;
  dataset.senderPortIdentity =
      PortIdentity{default_.clockIdentity, 0U};
  dataset.receiverPortIdentity =
      PortIdentity{default_.clockIdentity, 0U};
  return dataset;
}

void BoundaryClock::prune_records(PortRuntime& port, TimePointNs now) const {
  for (auto it = port.records.begin(); it != port.records.end();) {
    ForeignMasterRecord& record = it->second;
    while (!record.arrivals.empty()) {
      const TimePointNs arrival = record.arrivals.front();
      if (now > arrival &&
          (now - arrival) > config_.foreignMasterWindowNs) {
        record.arrivals.pop_front();
      } else {
        break;
      }
    }

    bool live = true;
    if (config_.announceReceiptTimeoutNs != 0U && now > record.lastSeen) {
      live = (now - record.lastSeen) <= config_.announceReceiptTimeoutNs;
    }
    if (!live) {
      it = port.records.erase(it);
    } else {
      ++it;
    }
  }
}

bool BoundaryClock::record_is_qualified(const ForeignMasterRecord& record,
                                        TimePointNs now) const {
  if (config_.announceReceiptTimeoutNs != 0U && now > record.lastSeen &&
      (now - record.lastSeen) > config_.announceReceiptTimeoutNs) {
    return false;
  }
  return record.arrivals.size() >=
         static_cast<std::size_t>(config_.foreignMasterThreshold);
}

AnnounceAcceptance BoundaryClock::receive_announce(
    std::uint16_t portNumber, const AnnounceDataset& announce,
    TimePointNs now) {
  const std::size_t index = port_index(portNumber);
  if (index == kNoPort) {
    return AnnounceAcceptance::REJECTED_UNKNOWN_PORT;
  }
  if (announce.senderPortIdentity.clockIdentity == default_.clockIdentity) {
    return AnnounceAcceptance::REJECTED_LOOPBACK;
  }
  if (announce.grandmasterIdentity == default_.clockIdentity) {
    return AnnounceAcceptance::REJECTED_LOOPBACK;
  }
  if (announce.stepsRemoved >= config_.maxStepsRemoved) {
    return AnnounceAcceptance::REJECTED_STEPS_REMOVED;
  }

  PortRuntime& port = ports_[index];

  AnnounceDataset dataset = announce;
  dataset.receiverPortIdentity =
      PortIdentity{default_.clockIdentity, portNumber};

  ForeignMasterRecord& record = port.records[dataset.senderPortIdentity];
  record.dataset = dataset;
  record.arrivals.push_back(now);
  if (now >= record.lastSeen) {
    record.lastSeen = now;
  }

  prune_records(port, now);

  const auto it = port.records.find(dataset.senderPortIdentity);
  if (it == port.records.end()) {
    return AnnounceAcceptance::ACCEPTED_PENDING;
  }
  return record_is_qualified(it->second, now)
             ? AnnounceAcceptance::ACCEPTED_QUALIFIED
             : AnnounceAcceptance::ACCEPTED_PENDING;
}

void BoundaryClock::apply_state(PortRuntime& port, PortState recommended,
                                TimePointNs now, bool& changed) {
  PortState next = recommended;

  if (recommended == PortState::MASTER) {
    if (config_.allowPreMaster && !port.hasBeenMaster) {
      if (!port.preMasterSince.has_value()) {
        port.preMasterSince = now;
      }
      const bool elapsed =
          now >= *port.preMasterSince &&
          (now - *port.preMasterSince) >= config_.preMasterDelayNs;
      if (elapsed) {
        next = PortState::MASTER;
        port.hasBeenMaster = true;
      } else {
        next = PortState::PRE_MASTER;
      }
    } else {
      next = PortState::MASTER;
      port.hasBeenMaster = true;
    }
    port.calibrated = false;
  } else if (recommended == PortState::SLAVE) {
    port.preMasterSince.reset();
    if (config_.requireCalibration && !port.calibrated) {
      next = PortState::UNCALIBRATED;
    } else {
      next = PortState::SLAVE;
    }
  } else {
    port.preMasterSince.reset();
    if (recommended == PortState::PASSIVE) {
      port.calibrated = false;
    }
  }

  if (port.state != next) {
    port.state = next;
    changed = true;
  }
}

const BmcaResult& BoundaryClock::update(TimePointNs now) {
  BmcaResult fresh{};
  fresh.ports.resize(ports_.size());

  if (!valid_) {
    for (std::size_t i = 0; i < ports_.size(); ++i) {
      ports_[i].state = PortState::FAULTY;
      fresh.ports[i].portNumber = ports_[i].portNumber;
      fresh.ports[i].state = PortState::FAULTY;
    }
    fresh.changed = true;
    fresh.branch = previousBranch_;
    fresh.parent = parent_;
    fresh.current = current_;
    result_ = std::move(fresh);
    return result_;
  }

  std::vector<std::optional<AnnounceDataset>> eRbest(ports_.size());

  for (std::size_t i = 0; i < ports_.size(); ++i) {
    PortRuntime& port = ports_[i];
    prune_records(port, now);

    std::optional<AnnounceDataset> best;
    for (const auto& entry : port.records) {
      const ForeignMasterRecord& record = entry.second;
      if (!record_is_qualified(record, now)) {
        continue;
      }
      if (!best.has_value() ||
          dataset_a_is_better(record.dataset, *best)) {
        best = record.dataset;
      }
    }
    eRbest[i] = best;
    fresh.ports[i].portNumber = port.portNumber;
    fresh.ports[i].eRbest = best;
  }

  std::optional<AnnounceDataset> eBest;
  std::size_t bestIndex = kNoPort;
  for (std::size_t i = 0; i < eRbest.size(); ++i) {
    if (!eRbest[i].has_value()) {
      continue;
    }
    if (!eBest.has_value() || dataset_a_is_better(*eRbest[i], *eBest)) {
      eBest = eRbest[i];
      bestIndex = i;
    }
  }
  fresh.eBest = eBest;
  fresh.eBestPortIndex = bestIndex;

  StateDecisionInput input{};
  input.local = local_dataset();
  input.eBest = eBest;
  input.eRbest = eRbest;
  const StateDecisionResult decision = run_state_decision(input);

  fresh.branch = decision.branch;
  fresh.slavePortIndex = decision.slavePortIndex;
  fresh.slaveSelected = decision.slaveSelected;

  for (std::size_t i = 0; i < eRbest.size(); ++i) {
    if (eRbest[i].has_value() && eBest.has_value()) {
      fresh.ports[i].hasComparisonWithBest = true;
      fresh.ports[i].comparisonWithBest =
          compare_datasets(*eRbest[i], *eBest);
    }
  }

  const bool slaveChanged = decision.slavePortIndex != previousSlaveIndex_;
  if (decision.slaveSelected && slaveChanged &&
      decision.slavePortIndex < ports_.size()) {
    ports_[decision.slavePortIndex].calibrated = false;
  }

  bool stateChanged = false;
  for (std::size_t i = 0; i < ports_.size(); ++i) {
    apply_state(ports_[i], decision.states[i], now, stateChanged);
    fresh.ports[i].state = ports_[i].state;
  }

  ParentDS newParent = parent_;
  CurrentDS newCurrent = current_;
  if (decision.slaveSelected && eBest.has_value()) {
    newParent.parentPortIdentity = eBest->senderPortIdentity;
    newParent.grandmasterIdentity = eBest->grandmasterIdentity;
    newParent.grandmasterClockQuality = eBest->grandmasterClockQuality;
    newParent.grandmasterPriority1 = eBest->grandmasterPriority1;
    newParent.grandmasterPriority2 = eBest->grandmasterPriority2;

    const std::uint32_t next =
        static_cast<std::uint32_t>(eBest->stepsRemoved) + 1U;
    newCurrent.stepsRemoved =
        next >= static_cast<std::uint32_t>(config_.maxStepsRemoved)
            ? config_.maxStepsRemoved
            : static_cast<std::uint16_t>(next);
  } else {
    newParent.parentPortIdentity =
        PortIdentity{default_.clockIdentity, 0U};
    newParent.grandmasterIdentity = default_.clockIdentity;
    newParent.grandmasterClockQuality = default_.clockQuality;
    newParent.grandmasterPriority1 = default_.priority1;
    newParent.grandmasterPriority2 = default_.priority2;
    newCurrent.stepsRemoved = 0U;
  }

  const bool parentChanged =
      !parent_equal(newParent, parent_) ||
      newCurrent.stepsRemoved != current_.stepsRemoved;
  parent_ = newParent;
  current_ = newCurrent;
  fresh.parent = parent_;
  fresh.current = current_;
  fresh.slaveChanged = slaveChanged;

  const bool bestChanged = !optional_dataset_equal(eBest, previousBest_);
  const bool branchChanged = decision.branch != previousBranch_;
  fresh.changed = stateChanged || bestChanged || branchChanged ||
                  parentChanged || slaveChanged;

  previousSlaveIndex_ = decision.slavePortIndex;
  previousBest_ = eBest;
  previousBranch_ = decision.branch;

  result_ = std::move(fresh);
  return result_;
}

PortState BoundaryClock::port_state(std::uint16_t portNumber) const {
  const std::size_t index = port_index(portNumber);
  if (index == kNoPort) {
    return PortState::FAULTY;
  }
  return ports_[index].state;
}

std::optional<AnnounceDataset> BoundaryClock::port_best(
    std::uint16_t portNumber) const {
  const std::size_t index = port_index(portNumber);
  if (index == kNoPort || index >= result_.ports.size()) {
    return std::nullopt;
  }
  return result_.ports[index].eRbest;
}

std::optional<AnnounceDataset> BoundaryClock::outgoing_announce(
    std::uint16_t portNumber) const {
  const std::size_t index = port_index(portNumber);
  if (index == kNoPort) {
    return std::nullopt;
  }
  if (ports_[index].state != PortState::MASTER) {
    return std::nullopt;
  }
  if (current_.stepsRemoved >= config_.maxStepsRemoved) {
    return std::nullopt;
  }

  AnnounceDataset announce{};
  announce.grandmasterPriority1 = parent_.grandmasterPriority1;
  announce.grandmasterClockQuality = parent_.grandmasterClockQuality;
  announce.grandmasterPriority2 = parent_.grandmasterPriority2;
  announce.grandmasterIdentity = parent_.grandmasterIdentity;
  announce.stepsRemoved = current_.stepsRemoved;
  announce.senderPortIdentity =
      PortIdentity{default_.clockIdentity, portNumber};
  return announce;
}

std::vector<std::pair<std::uint16_t, AnnounceDataset>>
BoundaryClock::master_announces() const {
  std::vector<std::pair<std::uint16_t, AnnounceDataset>> announcements;
  for (const PortRuntime& port : ports_) {
    const std::optional<AnnounceDataset> announce =
        outgoing_announce(port.portNumber);
    if (announce.has_value()) {
      announcements.emplace_back(port.portNumber, *announce);
    }
  }
  return announcements;
}

void BoundaryClock::mark_calibrated(std::uint16_t portNumber) {
  const std::size_t index = port_index(portNumber);
  if (index != kNoPort) {
    ports_[index].calibrated = true;
  }
}

}  // namespace ptp
