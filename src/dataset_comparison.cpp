#include "ptp/dataset_comparison.hpp"

namespace ptp {
namespace {

DatasetComparisonResult compare_part1(const AnnounceDataset& a,
                                      const AnnounceDataset& b) {
  if (a.grandmasterPriority1 != b.grandmasterPriority1) {
    return a.grandmasterPriority1 < b.grandmasterPriority1
               ? DatasetComparisonResult::A_BETTER_THAN_B
               : DatasetComparisonResult::B_BETTER_THAN_A;
  }
  if (a.grandmasterClockQuality.clockClass !=
      b.grandmasterClockQuality.clockClass) {
    return a.grandmasterClockQuality.clockClass <
                   b.grandmasterClockQuality.clockClass
               ? DatasetComparisonResult::A_BETTER_THAN_B
               : DatasetComparisonResult::B_BETTER_THAN_A;
  }
  if (a.grandmasterClockQuality.clockAccuracy !=
      b.grandmasterClockQuality.clockAccuracy) {
    return a.grandmasterClockQuality.clockAccuracy <
                   b.grandmasterClockQuality.clockAccuracy
               ? DatasetComparisonResult::A_BETTER_THAN_B
               : DatasetComparisonResult::B_BETTER_THAN_A;
  }
  if (a.grandmasterClockQuality.offsetScaledLogVariance !=
      b.grandmasterClockQuality.offsetScaledLogVariance) {
    return a.grandmasterClockQuality.offsetScaledLogVariance <
                   b.grandmasterClockQuality.offsetScaledLogVariance
               ? DatasetComparisonResult::A_BETTER_THAN_B
               : DatasetComparisonResult::B_BETTER_THAN_A;
  }
  if (a.grandmasterPriority2 != b.grandmasterPriority2) {
    return a.grandmasterPriority2 < b.grandmasterPriority2
               ? DatasetComparisonResult::A_BETTER_THAN_B
               : DatasetComparisonResult::B_BETTER_THAN_A;
  }
  if (a.grandmasterIdentity != b.grandmasterIdentity) {
    return a.grandmasterIdentity < b.grandmasterIdentity
               ? DatasetComparisonResult::A_BETTER_THAN_B
               : DatasetComparisonResult::B_BETTER_THAN_A;
  }
  // Same grandmaster; part 1 cannot decide.
  return DatasetComparisonResult::ERROR;
}

DatasetComparisonResult compare_part2(const AnnounceDataset& a,
                                      const AnnounceDataset& b) {
  const std::uint32_t aSteps = a.stepsRemoved;
  const std::uint32_t bSteps = b.stepsRemoved;

  // More than one hop apart: distance alone decides and the result is a plain
  // (non-topology-tie-break) ordering.
  if (aSteps > bSteps + 1U) {
    return DatasetComparisonResult::B_BETTER_THAN_A;
  }
  if (bSteps > aSteps + 1U) {
    return DatasetComparisonResult::A_BETTER_THAN_B;
  }

  // Exactly one hop apart. The relay cases detect that the two announces are
  // the same message traversing this clock in opposite directions. A dataset
  // whose sender is the other dataset's receiver is an echo of that other
  // announcement, so the echo loses.
  if (aSteps == bSteps + 1U) {
    if (a.receiverPortIdentity == b.senderPortIdentity) {
      return DatasetComparisonResult::A_BETTER_BY_TOPOLOGY;
    }
    if (a.senderPortIdentity == b.receiverPortIdentity) {
      return DatasetComparisonResult::B_BETTER_BY_TOPOLOGY;
    }
    return DatasetComparisonResult::B_BETTER_BY_TOPOLOGY;
  }
  if (bSteps == aSteps + 1U) {
    if (b.receiverPortIdentity == a.senderPortIdentity) {
      return DatasetComparisonResult::B_BETTER_BY_TOPOLOGY;
    }
    if (b.senderPortIdentity == a.receiverPortIdentity) {
      return DatasetComparisonResult::A_BETTER_BY_TOPOLOGY;
    }
    return DatasetComparisonResult::A_BETTER_BY_TOPOLOGY;
  }

  // Equal distance: the sender identity is the first tie-breaker.
  if (a.senderPortIdentity.clockIdentity != b.senderPortIdentity.clockIdentity) {
    return a.senderPortIdentity.clockIdentity <
                   b.senderPortIdentity.clockIdentity
               ? DatasetComparisonResult::A_BETTER_BY_TOPOLOGY
               : DatasetComparisonResult::B_BETTER_BY_TOPOLOGY;
  }
  if (a.senderPortIdentity.portNumber != b.senderPortIdentity.portNumber) {
    return a.senderPortIdentity.portNumber < b.senderPortIdentity.portNumber
               ? DatasetComparisonResult::A_BETTER_BY_TOPOLOGY
               : DatasetComparisonResult::B_BETTER_BY_TOPOLOGY;
  }

  // Same sender: the ingress port is the final tie-breaker.
  if (a.receiverPortIdentity == b.receiverPortIdentity) {
    return DatasetComparisonResult::ERROR;
  }
  if (a.receiverPortIdentity.clockIdentity !=
      b.receiverPortIdentity.clockIdentity) {
    return a.receiverPortIdentity.clockIdentity <
                   b.receiverPortIdentity.clockIdentity
               ? DatasetComparisonResult::A_BETTER_BY_TOPOLOGY
               : DatasetComparisonResult::B_BETTER_BY_TOPOLOGY;
  }
  return a.receiverPortIdentity.portNumber < b.receiverPortIdentity.portNumber
             ? DatasetComparisonResult::A_BETTER_BY_TOPOLOGY
             : DatasetComparisonResult::B_BETTER_BY_TOPOLOGY;
}

}  // namespace

DatasetComparisonResult compare_datasets(const AnnounceDataset& a,
                                         const AnnounceDataset& b) {
  const DatasetComparisonResult part1 = compare_part1(a, b);
  if (part1 != DatasetComparisonResult::ERROR) {
    return part1;
  }
  return compare_part2(a, b);
}

bool dataset_a_is_better(const AnnounceDataset& a, const AnnounceDataset& b) {
  return a_is_better(compare_datasets(a, b));
}

bool datasets_identical(const AnnounceDataset& a, const AnnounceDataset& b) {
  return compare_datasets(a, b) == DatasetComparisonResult::ERROR;
}

}  // namespace ptp
