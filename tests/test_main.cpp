#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ptp/bmca.hpp"

namespace {

using namespace ptp;

int g_checks = 0;
int g_failures = 0;

void check_impl(bool condition, const char* expression, const char* file,
                int line) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::fprintf(stderr, "FAIL %s:%d: %s\n", file, line, expression);
  }
}

#define CHECK(...) check_impl((__VA_ARGS__), #__VA_ARGS__, __FILE__, __LINE__)

constexpr TimePointNs kSecond = 1'000'000'000ULL;

ClockIdentity cid(std::uint64_t value) {
  return ClockIdentity::from_u64(value);
}

AnnounceDataset make_dataset(std::uint64_t gmId, std::uint8_t priority1,
                             std::uint8_t clockClass, std::uint16_t steps,
                             std::uint64_t senderClock,
                             std::uint16_t senderPort) {
  AnnounceDataset dataset{};
  dataset.grandmasterPriority1 = priority1;
  dataset.grandmasterClockQuality.clockClass = clockClass;
  dataset.grandmasterClockQuality.clockAccuracy = 0x21U;
  dataset.grandmasterClockQuality.offsetScaledLogVariance = 0x4000U;
  dataset.grandmasterPriority2 = 128U;
  dataset.grandmasterIdentity = cid(gmId);
  dataset.stepsRemoved = steps;
  dataset.senderPortIdentity =
      PortIdentity{cid(senderClock), senderPort};
  return dataset;
}

AnnounceDataset make_local(std::uint64_t id, std::uint8_t clockClass,
                           std::uint8_t priority1) {
  AnnounceDataset dataset =
      make_dataset(id, priority1, clockClass, 0U, id, 0U);
  dataset.receiverPortIdentity = PortIdentity{cid(id), 0U};
  return dataset;
}

DefaultDS make_default(std::uint64_t id, std::uint8_t clockClass,
                       std::uint8_t priority1 = 128U) {
  DefaultDS ds{};
  ds.clockIdentity = cid(id);
  ds.numberPorts = 1U;
  ds.clockQuality.clockClass = clockClass;
  ds.clockQuality.clockAccuracy = 0x21U;
  ds.clockQuality.offsetScaledLogVariance = 0x4000U;
  ds.priority1 = priority1;
  ds.priority2 = 128U;
  return ds;
}

BmcaConfig fast_config() {
  BmcaConfig config{};
  config.foreignMasterWindowNs = 10U * kSecond;
  config.announceReceiptTimeoutNs = 10U * kSecond;
  config.foreignMasterThreshold = 2U;
  return config;
}

AnnounceAcceptance feed_twice(BoundaryClock& clock, std::uint16_t port,
                              const AnnounceDataset& dataset,
                              TimePointNs first, TimePointNs second) {
  clock.receive_announce(port, dataset, first);
  return clock.receive_announce(port, dataset, second);
}

void test_part1_order() {
  const AnnounceDataset base =
      make_dataset(0x100U, 10U, 6U, 1U, 0x200U, 1U);

  {
    AnnounceDataset a = base;
    AnnounceDataset b = base;
    b.grandmasterPriority1 = 20U;
    CHECK(compare_datasets(a, b) == DatasetComparisonResult::A_BETTER_THAN_B);
    CHECK(compare_datasets(b, a) == DatasetComparisonResult::B_BETTER_THAN_A);
  }
  {
    AnnounceDataset a = base;
    AnnounceDataset b = base;
    b.grandmasterClockQuality.clockClass = 7U;
    CHECK(compare_datasets(a, b) == DatasetComparisonResult::A_BETTER_THAN_B);
  }
  {
    AnnounceDataset a = base;
    AnnounceDataset b = base;
    b.grandmasterClockQuality.clockAccuracy = 0x22U;
    CHECK(compare_datasets(a, b) == DatasetComparisonResult::A_BETTER_THAN_B);
  }
  {
    AnnounceDataset a = base;
    AnnounceDataset b = base;
    b.grandmasterClockQuality.offsetScaledLogVariance = 0x4001U;
    CHECK(compare_datasets(a, b) == DatasetComparisonResult::A_BETTER_THAN_B);
  }
  {
    AnnounceDataset a = base;
    AnnounceDataset b = base;
    b.grandmasterPriority2 = 129U;
    CHECK(compare_datasets(a, b) == DatasetComparisonResult::A_BETTER_THAN_B);
  }
  {
    AnnounceDataset a = base;
    AnnounceDataset b = base;
    b.grandmasterIdentity = cid(0x101U);
    CHECK(compare_datasets(a, b) == DatasetComparisonResult::A_BETTER_THAN_B);
  }

  // Part 1 must take precedence over topology fields.
  {
    AnnounceDataset a = base;
    AnnounceDataset b = base;
    a.stepsRemoved = 200U;
    b.stepsRemoved = 0U;
    b.grandmasterPriority1 = 11U;
    CHECK(compare_datasets(a, b) == DatasetComparisonResult::A_BETTER_THAN_B);
  }
}

void test_part2_topology() {
  const AnnounceDataset base =
      make_dataset(0x100U, 10U, 6U, 0U, 0x200U, 1U);

  // Distance decides and returns a plain ordering when more than one hop apart.
  {
    AnnounceDataset a = base;
    AnnounceDataset b = base;
    a.stepsRemoved = 5U;
    CHECK(compare_datasets(a, b) ==
          DatasetComparisonResult::B_BETTER_THAN_A);
    CHECK(compare_datasets(b, a) ==
          DatasetComparisonResult::A_BETTER_THAN_B);
  }

  // One hop apart without a relay relation is a topology decision.
  {
    AnnounceDataset a = base;
    AnnounceDataset b = base;
    a.stepsRemoved = 1U;
    a.senderPortIdentity = PortIdentity{cid(0x201U), 1U};
    b.senderPortIdentity = PortIdentity{cid(0x202U), 1U};
    a.receiverPortIdentity = PortIdentity{cid(0x300U), 1U};
    b.receiverPortIdentity = PortIdentity{cid(0x300U), 2U};
    CHECK(compare_datasets(a, b) ==
          DatasetComparisonResult::B_BETTER_BY_TOPOLOGY);
    CHECK(compare_datasets(b, a) ==
          DatasetComparisonResult::A_BETTER_BY_TOPOLOGY);
  }

  // Same distance: sender ClockIdentity, then PortNumber decides.
  {
    AnnounceDataset a = base;
    AnnounceDataset b = base;
    a.stepsRemoved = 1U;
    b.stepsRemoved = 1U;
    a.senderPortIdentity = PortIdentity{cid(0x201U), 1U};
    b.senderPortIdentity = PortIdentity{cid(0x201U), 2U};
    CHECK(compare_datasets(a, b) ==
          DatasetComparisonResult::A_BETTER_BY_TOPOLOGY);
    CHECK(compare_datasets(b, a) ==
          DatasetComparisonResult::B_BETTER_BY_TOPOLOGY);
  }
  {
    AnnounceDataset a = base;
    AnnounceDataset b = base;
    a.senderPortIdentity = PortIdentity{cid(0x201U), 1U};
    b.senderPortIdentity = PortIdentity{cid(0x202U), 1U};
    CHECK(compare_datasets(a, b) ==
          DatasetComparisonResult::A_BETTER_BY_TOPOLOGY);
  }

  // Same sender: the ingress port is the final tie-breaker.
  {
    AnnounceDataset a = base;
    AnnounceDataset b = base;
    a.stepsRemoved = 1U;
    b.stepsRemoved = 1U;
    a.receiverPortIdentity = PortIdentity{cid(0x300U), 1U};
    b.receiverPortIdentity = PortIdentity{cid(0x300U), 2U};
    CHECK(compare_datasets(a, b) ==
          DatasetComparisonResult::A_BETTER_BY_TOPOLOGY);
    CHECK(compare_datasets(b, a) ==
          DatasetComparisonResult::B_BETTER_BY_TOPOLOGY);
  }

  // Relay special cases: an echo (sender equal to the other receiver) loses.
  {
    AnnounceDataset a = base;
    AnnounceDataset b = base;
    a.stepsRemoved = 1U;
    b.stepsRemoved = 0U;
    a.senderPortIdentity = PortIdentity{cid(0x500U), 1U};
    b.receiverPortIdentity = PortIdentity{cid(0x500U), 1U};
    CHECK(compare_datasets(a, b) ==
          DatasetComparisonResult::B_BETTER_BY_TOPOLOGY);
    CHECK(compare_datasets(b, a) ==
          DatasetComparisonResult::A_BETTER_BY_TOPOLOGY);
  }
  {
    AnnounceDataset a = base;
    AnnounceDataset b = base;
    a.stepsRemoved = 1U;
    b.stepsRemoved = 0U;
    b.senderPortIdentity = PortIdentity{cid(0x600U), 1U};
    a.receiverPortIdentity = PortIdentity{cid(0x600U), 1U};
    CHECK(compare_datasets(a, b) ==
          DatasetComparisonResult::A_BETTER_BY_TOPOLOGY);
    CHECK(compare_datasets(b, a) ==
          DatasetComparisonResult::B_BETTER_BY_TOPOLOGY);
  }
  {
    AnnounceDataset a = base;
    AnnounceDataset b = base;
    a.stepsRemoved = 0U;
    b.stepsRemoved = 1U;
    a.senderPortIdentity = PortIdentity{cid(0x700U), 1U};
    b.receiverPortIdentity = PortIdentity{cid(0x700U), 1U};
    CHECK(compare_datasets(a, b) ==
          DatasetComparisonResult::B_BETTER_BY_TOPOLOGY);
  }
  {
    AnnounceDataset a = base;
    AnnounceDataset b = base;
    a.stepsRemoved = 0U;
    b.stepsRemoved = 1U;
    b.senderPortIdentity = PortIdentity{cid(0x800U), 1U};
    a.receiverPortIdentity = PortIdentity{cid(0x800U), 1U};
    CHECK(compare_datasets(a, b) ==
          DatasetComparisonResult::A_BETTER_BY_TOPOLOGY);
  }

  // Identical datasets cannot be ordered.
  {
    AnnounceDataset a = base;
    AnnounceDataset b = base;
    CHECK(compare_datasets(a, b) == DatasetComparisonResult::ERROR);
    CHECK(datasets_identical(a, b));
    b.grandmasterIdentity = cid(0x101U);
    CHECK(!datasets_identical(a, b));
  }
}

void test_state_decision_class_limit() {
  const AnnounceDataset foreign =
      make_dataset(0xF00U, 10U, 6U, 0U, 0xF00U, 1U);

  // clockClass <= 127 must never enter SLAVE.
  const std::uint8_t masterOnlyClasses[] = {6U, 127U};
  for (std::uint8_t localClass : masterOnlyClasses) {
    StateDecisionInput input{};
    input.local = make_local(0xAAA0U, localClass, 128U);
    input.eBest = foreign;
    input.eRbest = {foreign, std::nullopt};
    const StateDecisionResult result = run_state_decision(input);
    CHECK(result.branch == StateDecisionBranch::M3);
    CHECK(!result.slaveSelected);
    CHECK(result.states[0] == PortState::MASTER);
    CHECK(result.states[1] == PortState::MASTER);
  }

  // clockClass 128 is allowed to become a slave.
  {
    StateDecisionInput input{};
    input.local = make_local(0xAAA0U, 128U, 128U);
    input.eBest = foreign;
    input.eRbest = {foreign, std::nullopt};
    const StateDecisionResult result = run_state_decision(input);
    CHECK(result.branch == StateDecisionBranch::S1);
    CHECK(result.slaveSelected);
    CHECK(result.slavePortIndex == 0U);
    CHECK(result.states[0] == PortState::SLAVE);
    CHECK(result.states[1] == PortState::MASTER);
  }
}

void test_state_decision_branches() {
  // M1 / M2: local clock wins.
  {
    StateDecisionInput input{};
    input.local = make_local(0xAAA0U, 127U, 1U);
    input.eRbest = {std::nullopt};
    const StateDecisionResult result = run_state_decision(input);
    CHECK(result.branch == StateDecisionBranch::M1);
    CHECK(result.states[0] == PortState::MASTER);
  }
  {
    StateDecisionInput input{};
    input.local = make_local(0xAAA0U, 248U, 1U);
    input.eRbest = {std::nullopt};
    const StateDecisionResult result = run_state_decision(input);
    CHECK(result.branch == StateDecisionBranch::M2);
    CHECK(result.states[0] == PortState::MASTER);
  }

  // P1: same-GM redundant path is passive.
  {
    AnnounceDataset a =
        make_dataset(0xF00U, 10U, 6U, 1U, 0xB00U, 1U);
    AnnounceDataset b = a;
    b.senderPortIdentity = PortIdentity{cid(0xB00U), 2U};
    StateDecisionInput input{};
    input.local = make_local(0xAAA0U, 248U, 128U);
    input.eBest = a;
    input.eRbest = {a, b};
    const StateDecisionResult result = run_state_decision(input);
    CHECK(result.branch == StateDecisionBranch::P1);
    CHECK(result.states[0] == PortState::SLAVE);
    CHECK(result.states[1] == PortState::PASSIVE);
  }

  // P2: a master-only foreign GM that is not selected cannot share a link.
  {
    AnnounceDataset best =
        make_dataset(0xF00U, 10U, 248U, 0U, 0xF00U, 1U);
    AnnounceDataset masterOnly =
        make_dataset(0xF01U, 20U, 6U, 0U, 0xF01U, 1U);
    StateDecisionInput input{};
    input.local = make_local(0xAAA0U, 248U, 128U);
    input.eBest = best;
    input.eRbest = {best, masterOnly};
    const StateDecisionResult result = run_state_decision(input);
    CHECK(result.branch == StateDecisionBranch::P2);
    CHECK(result.states[0] == PortState::SLAVE);
    CHECK(result.states[1] == PortState::PASSIVE);
  }
}

void test_same_gm_loop_passive() {
  const DefaultDS ds = make_default(0xAAA0U, 248U);
  BmcaConfig config = fast_config();

  BoundaryClock clock(ds, {PortConfig{1U}, PortConfig{2U}}, config);
  clock.initialize(0U);

  AnnounceDataset first =
      make_dataset(0x1111U, 10U, 6U, 1U, 0x2222U, 1U);
  AnnounceDataset second = first;
  second.senderPortIdentity = PortIdentity{cid(0x2222U), 2U};

  CHECK(feed_twice(clock, 1U, first, 0U, kSecond) ==
        AnnounceAcceptance::ACCEPTED_QUALIFIED);
  CHECK(feed_twice(clock, 2U, second, 0U, kSecond) ==
        AnnounceAcceptance::ACCEPTED_QUALIFIED);

  const BmcaResult& result = clock.update(kSecond);
  CHECK(result.branch == StateDecisionBranch::P1);
  CHECK(result.slaveSelected);
  CHECK(result.slavePortIndex == 0U);
  CHECK(clock.port_state(1U) == PortState::SLAVE);
  CHECK(clock.port_state(2U) == PortState::PASSIVE);
  CHECK(result.current.stepsRemoved == 2U);
  CHECK(result.parent.grandmasterIdentity == cid(0x1111U));
  CHECK(result.parent.parentPortIdentity ==
        PortIdentity{cid(0x2222U), 1U});
  CHECK(!clock.outgoing_announce(1U).has_value());
  CHECK(!clock.outgoing_announce(2U).has_value());

  int slaveCount = 0;
  int passiveCount = 0;
  for (const PortDecision& port : result.ports) {
    if (port.state == PortState::SLAVE) {
      ++slaveCount;
    }
    if (port.state == PortState::PASSIVE) {
      ++passiveCount;
    }
  }
  CHECK(slaveCount == 1);
  CHECK(passiveCount == 1);
}

void test_same_gm_loop_step_delta_one() {
  const DefaultDS ds = make_default(0xAAA1U, 248U);
  BmcaConfig config = fast_config();

  BoundaryClock clock(ds, {PortConfig{1U}, PortConfig{2U}}, config);
  clock.initialize(0U);

  AnnounceDataset first =
      make_dataset(0x1111U, 10U, 6U, 1U, 0x2222U, 1U);
  AnnounceDataset second =
      make_dataset(0x1111U, 10U, 6U, 2U, 0x2222U, 2U);

  feed_twice(clock, 1U, first, 0U, kSecond);
  feed_twice(clock, 2U, second, 0U, kSecond);
  const BmcaResult& result = clock.update(kSecond);

  CHECK(result.branch == StateDecisionBranch::P1);
  CHECK(clock.port_state(1U) == PortState::SLAVE);
  CHECK(clock.port_state(2U) == PortState::PASSIVE);
  CHECK(result.current.stepsRemoved == 2U);
}

void test_three_port_ring() {
  const DefaultDS ds = make_default(0xAAA4U, 248U);
  BmcaConfig config = fast_config();

  BoundaryClock clock(ds,
                      {PortConfig{1U}, PortConfig{2U}, PortConfig{3U}},
                      config);
  clock.initialize(0U);

  // Two equal-cost paths to grandmaster G, plus one distinct downstream branch.
  const AnnounceDataset via_primary =
      make_dataset(0x1111U, 10U, 6U, 1U, 0x2222U, 1U);
  const AnnounceDataset via_secondary =
      make_dataset(0x1111U, 10U, 6U, 1U, 0x2222U, 2U);
  const AnnounceDataset downstream =
      make_dataset(0x3333U, 50U, 248U, 1U, 0x3333U, 1U);

  feed_twice(clock, 1U, via_primary, 0U, kSecond);
  feed_twice(clock, 2U, via_secondary, 0U, kSecond);
  feed_twice(clock, 3U, downstream, 0U, kSecond);
  const BmcaResult& result = clock.update(kSecond);

  CHECK(result.branch == StateDecisionBranch::P1);
  CHECK(clock.port_state(1U) == PortState::SLAVE);
  CHECK(clock.port_state(2U) == PortState::PASSIVE);
  CHECK(clock.port_state(3U) == PortState::MASTER);
  CHECK(result.current.stepsRemoved == 2U);
  CHECK(result.parent.grandmasterIdentity == cid(0x1111U));

  // Only the downstream port advertises the grandmaster.
  const auto announcements = clock.master_announces();
  CHECK(announcements.size() == 1U);
  if (announcements.size() == 1U) {
    CHECK(announcements[0].first == 3U);
    CHECK(announcements[0].second.grandmasterIdentity == cid(0x1111U));
    CHECK(announcements[0].second.stepsRemoved == 2U);
  }
}

void test_redundant_path_failover() {
  const DefaultDS ds = make_default(0xAAA5U, 248U);
  BmcaConfig config = fast_config();
  config.foreignMasterWindowNs = 10U * kSecond;
  config.announceReceiptTimeoutNs = 2U * kSecond;

  BoundaryClock clock(ds, {PortConfig{1U}, PortConfig{2U}}, config);
  clock.initialize(0U);

  const AnnounceDataset via_primary =
      make_dataset(0x1111U, 10U, 6U, 1U, 0x2222U, 1U);
  const AnnounceDataset via_secondary =
      make_dataset(0x1111U, 10U, 6U, 1U, 0x2222U, 2U);

  feed_twice(clock, 1U, via_primary, 0U, kSecond);
  feed_twice(clock, 2U, via_secondary, 0U, kSecond);
  clock.update(kSecond);

  CHECK(clock.port_state(1U) == PortState::SLAVE);
  CHECK(clock.port_state(2U) == PortState::PASSIVE);
  CHECK(clock.parent_ds().parentPortIdentity ==
        PortIdentity{cid(0x2222U), 1U});

  // Primary path expires; the passive redundant path takes over.
  const TimePointNs takeover = 4U * kSecond;
  clock.receive_announce(2U, via_secondary, takeover);
  const BmcaResult& result = clock.update(takeover);

  CHECK(result.slaveChanged);
  CHECK(clock.port_state(1U) == PortState::MASTER);
  CHECK(clock.port_state(2U) == PortState::SLAVE);
  CHECK(result.parent.grandmasterIdentity == cid(0x1111U));
  CHECK(result.parent.parentPortIdentity ==
        PortIdentity{cid(0x2222U), 2U});
  CHECK(result.current.stepsRemoved == 2U);

  int slaveCount = 0;
  for (const PortDecision& port : result.ports) {
    if (port.state == PortState::SLAVE) {
      ++slaveCount;
    }
  }
  CHECK(slaveCount == 1);

  const std::optional<AnnounceDataset> announce =
      clock.outgoing_announce(1U);
  CHECK(announce.has_value());
  if (announce.has_value()) {
    CHECK(announce->grandmasterIdentity == cid(0x1111U));
    CHECK(announce->stepsRemoved == 2U);
  }
}

void test_qualification_and_filters() {
  const DefaultDS ds = make_default(0xAAA2U, 248U);

  {
    BmcaConfig config = fast_config();
    config.foreignMasterWindowNs = 2U * kSecond;
    config.announceReceiptTimeoutNs = 100U * kSecond;
    BoundaryClock clock(ds, {PortConfig{1U}}, config);
    clock.initialize(0U);

    const AnnounceDataset foreign =
        make_dataset(0xF00U, 10U, 6U, 0U, 0xF00U, 1U);

    CHECK(clock.receive_announce(1U, foreign, 0U) ==
          AnnounceAcceptance::ACCEPTED_PENDING);
    clock.update(0U);
    CHECK(!clock.last_result().eBest.has_value());
    CHECK(clock.port_state(1U) == PortState::MASTER);
    CHECK(clock.last_result().branch == StateDecisionBranch::M2);

    CHECK(clock.receive_announce(1U, foreign, kSecond) ==
          AnnounceAcceptance::ACCEPTED_QUALIFIED);
    clock.update(kSecond);
    CHECK(clock.last_result().eBest.has_value());
    CHECK(clock.port_state(1U) == PortState::SLAVE);
  }

  // A second Announce outside the qualification window does not qualify.
  {
    BmcaConfig config = fast_config();
    config.foreignMasterWindowNs = 2U * kSecond;
    config.announceReceiptTimeoutNs = 100U * kSecond;
    BoundaryClock clock(ds, {PortConfig{1U}}, config);
    clock.initialize(0U);

    const AnnounceDataset foreign =
        make_dataset(0xF00U, 10U, 6U, 0U, 0xF00U, 1U);

    CHECK(clock.receive_announce(1U, foreign, 0U) ==
          AnnounceAcceptance::ACCEPTED_PENDING);
    CHECK(clock.receive_announce(1U, foreign, 3U * kSecond) ==
          AnnounceAcceptance::ACCEPTED_PENDING);
    clock.update(3U * kSecond);
    CHECK(!clock.last_result().eBest.has_value());
    CHECK(clock.port_state(1U) == PortState::MASTER);
  }

  // Loopback, step-limit and unknown-port filtering.
  {
    BmcaConfig config = fast_config();
    BoundaryClock clock(ds, {PortConfig{1U}}, config);
    clock.initialize(0U);

    AnnounceDataset dataset =
        make_dataset(0xF00U, 10U, 6U, 0U, 0xAAA2U, 1U);
    CHECK(clock.receive_announce(1U, dataset, 0U) ==
          AnnounceAcceptance::REJECTED_LOOPBACK);

    dataset = make_dataset(0xAAA2U, 10U, 6U, 0U, 0xF00U, 1U);
    CHECK(clock.receive_announce(1U, dataset, 0U) ==
          AnnounceAcceptance::REJECTED_LOOPBACK);

    dataset = make_dataset(0xF00U, 10U, 6U, 255U, 0xF00U, 1U);
    CHECK(clock.receive_announce(1U, dataset, 0U) ==
          AnnounceAcceptance::REJECTED_STEPS_REMOVED);

    dataset = make_dataset(0xF00U, 10U, 6U, 254U, 0xF00U, 1U);
    CHECK(clock.receive_announce(1U, dataset, 0U) ==
          AnnounceAcceptance::ACCEPTED_PENDING);

    CHECK(clock.receive_announce(99U, dataset, 0U) ==
          AnnounceAcceptance::REJECTED_UNKNOWN_PORT);
  }
}

void test_timeout_switchover() {
  const DefaultDS ds = make_default(0xAAA3U, 248U);
  BmcaConfig config = fast_config();
  config.foreignMasterWindowNs = 10U * kSecond;
  config.announceReceiptTimeoutNs = 2U * kSecond;

  BoundaryClock clock(ds, {PortConfig{1U}, PortConfig{2U}}, config);
  clock.initialize(0U);

  const AnnounceDataset gm_a =
      make_dataset(0xA000U, 10U, 6U, 0U, 0xA000U, 1U);
  const AnnounceDataset gm_b =
      make_dataset(0xB000U, 20U, 248U, 0U, 0xB000U, 1U);

  feed_twice(clock, 1U, gm_a, 0U, kSecond);
  feed_twice(clock, 2U, gm_b, 0U, kSecond);
  const BmcaResult& first = clock.update(kSecond);

  CHECK(first.slaveSelected);
  CHECK(first.slavePortIndex == 0U);
  CHECK(clock.port_state(1U) == PortState::SLAVE);
  CHECK(clock.port_state(2U) == PortState::MASTER);
  CHECK(first.branch == StateDecisionBranch::S1);
  CHECK(first.parent.grandmasterIdentity == cid(0xA000U));
  CHECK(first.current.stepsRemoved == 1U);
  CHECK(clock.outgoing_announce(1U).has_value() == false);
  CHECK(clock.outgoing_announce(2U).has_value());

  const TimePointNs refresh = 3U * kSecond + 500'000'000ULL;
  clock.receive_announce(2U, gm_b, refresh);
  const BmcaResult& second = clock.update(refresh);

  CHECK(second.slaveChanged);
  CHECK(second.slaveSelected);
  CHECK(second.slavePortIndex == 1U);
  CHECK(clock.port_state(1U) == PortState::MASTER);
  CHECK(clock.port_state(2U) == PortState::SLAVE);
  CHECK(second.parent.grandmasterIdentity == cid(0xB000U));
  CHECK(second.parent.parentPortIdentity ==
        PortIdentity{cid(0xB000U), 1U});
  CHECK(second.current.stepsRemoved == 1U);

  int slaveCount = 0;
  for (const PortDecision& port : second.ports) {
    if (port.state == PortState::SLAVE) {
      ++slaveCount;
    }
  }
  CHECK(slaveCount == 1);

  const std::optional<AnnounceDataset> announce =
      clock.outgoing_announce(1U);
  CHECK(announce.has_value());
  if (announce.has_value()) {
    CHECK(announce->grandmasterIdentity == cid(0xB000U));
    CHECK(announce->stepsRemoved == 1U);
    CHECK(announce->senderPortIdentity == PortIdentity{cid(0xAAA3U), 1U});
  }
  CHECK(!clock.outgoing_announce(2U).has_value());

  // Once every foreign master has timed out the BC degrades to grandmaster.
  const TimePointNs farFuture = 6U * kSecond;
  const BmcaResult& third = clock.update(farFuture);
  CHECK(!third.eBest.has_value());
  CHECK(!third.slaveSelected);
  CHECK(third.branch == StateDecisionBranch::M2);
  CHECK(clock.port_state(1U) == PortState::MASTER);
  CHECK(clock.port_state(2U) == PortState::MASTER);
  CHECK(third.current.stepsRemoved == 0U);
  CHECK(third.parent.grandmasterIdentity == cid(0xAAA3U));
}

void test_steps_cascade() {
  BmcaConfig config = fast_config();

  const AnnounceDataset gm =
      make_dataset(0x9000U, 10U, 6U, 0U, 0x9000U, 1U);

  DefaultDS ds1 = make_default(0x1001U, 248U);
  ds1.numberPorts = 2U;
  BoundaryClock bc1(ds1, {PortConfig{1U}, PortConfig{2U}}, config);
  bc1.initialize(0U);
  feed_twice(bc1, 1U, gm, 0U, kSecond);
  bc1.update(kSecond);
  CHECK(bc1.current_ds().stepsRemoved == 1U);
  CHECK(bc1.port_state(1U) == PortState::SLAVE);
  CHECK(bc1.port_state(2U) == PortState::MASTER);

  const std::optional<AnnounceDataset> out1 = bc1.outgoing_announce(2U);
  CHECK(out1.has_value());
  if (!out1.has_value()) {
    return;
  }
  CHECK(out1->grandmasterIdentity == cid(0x9000U));
  CHECK(out1->stepsRemoved == 1U);
  CHECK(out1->senderPortIdentity == PortIdentity{cid(0x1001U), 2U});

  DefaultDS ds2 = make_default(0x1002U, 248U);
  ds2.numberPorts = 2U;
  BoundaryClock bc2(ds2, {PortConfig{1U}, PortConfig{2U}}, config);
  bc2.initialize(0U);
  feed_twice(bc2, 1U, *out1, 0U, kSecond);
  bc2.update(kSecond);
  CHECK(bc2.current_ds().stepsRemoved == 2U);
  CHECK(bc2.parent_ds().grandmasterIdentity == cid(0x9000U));
  CHECK(bc2.parent_ds().parentPortIdentity ==
        PortIdentity{cid(0x1001U), 2U});

  const std::optional<AnnounceDataset> out2 = bc2.outgoing_announce(2U);
  CHECK(out2.has_value());
  if (!out2.has_value()) {
    return;
  }
  CHECK(out2->stepsRemoved == 2U);
  CHECK(out2->senderPortIdentity == PortIdentity{cid(0x1002U), 2U});

  DefaultDS ds3 = make_default(0x1003U, 248U);
  ds3.numberPorts = 2U;
  BoundaryClock bc3(ds3, {PortConfig{1U}, PortConfig{2U}}, config);
  bc3.initialize(0U);
  feed_twice(bc3, 1U, *out2, 0U, kSecond);
  bc3.update(kSecond);
  CHECK(bc3.current_ds().stepsRemoved == 3U);
  CHECK(bc3.parent_ds().parentPortIdentity ==
        PortIdentity{cid(0x1002U), 2U});

  const std::optional<AnnounceDataset> out3 = bc3.outgoing_announce(2U);
  CHECK(out3.has_value());
  if (out3.has_value()) {
    CHECK(out3->stepsRemoved == 3U);
  }
}

void test_pre_master_and_calibration() {
  {
    BmcaConfig config = fast_config();
    config.allowPreMaster = true;
    config.preMasterDelayNs = kSecond;
    BoundaryClock clock(make_default(0xBBB0U, 248U), {PortConfig{1U}},
                        config);
    clock.initialize(0U);

    clock.update(0U);
    CHECK(clock.port_state(1U) == PortState::PRE_MASTER);
    clock.update(kSecond / 2U);
    CHECK(clock.port_state(1U) == PortState::PRE_MASTER);
    clock.update(kSecond);
    CHECK(clock.port_state(1U) == PortState::MASTER);
  }

  {
    BmcaConfig config = fast_config();
    config.requireCalibration = true;
    BoundaryClock clock(make_default(0xBBB1U, 248U), {PortConfig{1U}},
                        config);
    clock.initialize(0U);

    const AnnounceDataset foreign =
        make_dataset(0xF00U, 10U, 6U, 0U, 0xF00U, 1U);
    feed_twice(clock, 1U, foreign, 0U, kSecond);
    clock.update(kSecond);
    CHECK(clock.port_state(1U) == PortState::UNCALIBRATED);

    clock.mark_calibrated(1U);
    clock.update(kSecond + 1U);
    CHECK(clock.port_state(1U) == PortState::SLAVE);
  }
}

void test_outgoing_announce() {
  {
    BmcaConfig config = fast_config();
    BoundaryClock clock(make_default(0xCCC0U, 248U), {PortConfig{1U}},
                        config);
    clock.initialize(0U);
    const BmcaResult& result = clock.update(0U);
    CHECK(result.branch == StateDecisionBranch::M2);
    CHECK(clock.port_state(1U) == PortState::MASTER);
    CHECK(result.current.stepsRemoved == 0U);

    const std::optional<AnnounceDataset> announce =
        clock.outgoing_announce(1U);
    CHECK(announce.has_value());
    if (announce.has_value()) {
      CHECK(announce->grandmasterIdentity == cid(0xCCC0U));
      CHECK(announce->grandmasterPriority1 == 128U);
      CHECK(announce->stepsRemoved == 0U);
      CHECK(announce->senderPortIdentity ==
            PortIdentity{cid(0xCCC0U), 1U});
    }

    const auto all = clock.master_announces();
    CHECK(all.size() == 1U);
  }

  // cascade limit: E_best at 254 produces currentDS 255 which cannot be sent.
  {
    BmcaConfig config = fast_config();
    BoundaryClock clock(make_default(0xCCC1U, 248U),
                        {PortConfig{1U}, PortConfig{2U}}, config);
    clock.initialize(0U);
    const AnnounceDataset foreign =
        make_dataset(0xF00U, 10U, 6U, 254U, 0xF00U, 1U);
    feed_twice(clock, 1U, foreign, 0U, kSecond);
    const BmcaResult& result = clock.update(kSecond);
    CHECK(result.current.stepsRemoved == 255U);
    CHECK(clock.port_state(1U) == PortState::SLAVE);
    CHECK(clock.port_state(2U) == PortState::MASTER);
    CHECK(!clock.outgoing_announce(2U).has_value());
  }
}

void test_master_only_end_to_end() {
  BmcaConfig config = fast_config();
  BoundaryClock clock(make_default(0xDDD0U, 6U), {PortConfig{1U},
                                                  PortConfig{2U}},
                      config);
  clock.initialize(0U);

  const AnnounceDataset foreign =
      make_dataset(0xF00U, 10U, 248U, 0U, 0xF00U, 1U);
  feed_twice(clock, 1U, foreign, 0U, kSecond);
  const BmcaResult& result = clock.update(kSecond);

  CHECK(result.branch == StateDecisionBranch::M3);
  CHECK(!result.slaveSelected);
  CHECK(clock.port_state(1U) == PortState::MASTER);
  CHECK(clock.port_state(2U) == PortState::MASTER);
  CHECK(result.parent.grandmasterIdentity == cid(0xDDD0U));
  CHECK(result.current.stepsRemoved == 0U);

  // No foreign master at all: clockClass <= 127 gives M1.
  BoundaryClock idle(make_default(0xDDD1U, 6U), {PortConfig{1U}}, config);
  idle.initialize(0U);
  const BmcaResult& idleResult = idle.update(0U);
  CHECK(idleResult.branch == StateDecisionBranch::M1);
  CHECK(idle.port_state(1U) == PortState::MASTER);
}

void test_invalid_configuration() {
  BmcaConfig config = fast_config();

  BoundaryClock duplicate(make_default(0xEEE0U, 248U),
                          {PortConfig{1U}, PortConfig{1U}}, config);
  CHECK(!duplicate.is_valid());
  duplicate.initialize(0U);
  duplicate.update(0U);
  CHECK(duplicate.port_state(1U) == PortState::FAULTY);

  BoundaryClock empty(make_default(0xEEE1U, 248U), {}, config);
  CHECK(!empty.is_valid());
}

void test_state_lifecycle_basics() {
  BmcaConfig config = fast_config();
  BoundaryClock clock(make_default(0xFFF0U, 248U), {PortConfig{1U}},
                      config);

  CHECK(clock.port_state(1U) == PortState::INITIALIZING);
  clock.initialize(0U);
  CHECK(clock.port_state(1U) == PortState::LISTENING);
  CHECK(clock.last_result().changed);

  CHECK(std::string(to_string(PortState::INITIALIZING)) == "INITIALIZING");
  CHECK(std::string(to_string(PortState::LISTENING)) == "LISTENING");
  CHECK(std::string(to_string(PortState::PRE_MASTER)) == "PRE_MASTER");
  CHECK(std::string(to_string(PortState::MASTER)) == "MASTER");
  CHECK(std::string(to_string(PortState::PASSIVE)) == "PASSIVE");
  CHECK(std::string(to_string(PortState::UNCALIBRATED)) == "UNCALIBRATED");
  CHECK(std::string(to_string(PortState::SLAVE)) == "SLAVE");
  CHECK(std::string(to_string(PortState::FAULTY)) == "FAULTY");

  CHECK(std::string(to_string(DatasetComparisonResult::A_BETTER_BY_TOPOLOGY)) ==
        "A_BETTER_BY_TOPOLOGY");
  CHECK(std::string(to_string(StateDecisionBranch::P1)) == "P1");
  CHECK(std::string(to_string(AnnounceAcceptance::ACCEPTED_QUALIFIED)) ==
        "ACCEPTED_QUALIFIED");
}

}  // namespace

int main() {
  test_part1_order();
  test_part2_topology();
  test_state_decision_class_limit();
  test_state_decision_branches();
  test_same_gm_loop_passive();
  test_same_gm_loop_step_delta_one();
  test_three_port_ring();
  test_redundant_path_failover();
  test_qualification_and_filters();
  test_timeout_switchover();
  test_steps_cascade();
  test_pre_master_and_calibration();
  test_outgoing_announce();
  test_master_only_end_to_end();
  test_invalid_configuration();
  test_state_lifecycle_basics();

  std::printf("checks: %d, failures: %d\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
