#pragma once

#include "cgv2/cgroup_tree.hpp"
#include "cgv2/fixed_point.hpp"
#include "cgv2/oom.hpp"
#include "cgv2/protection.hpp"
#include "cgv2/reclaim.hpp"

#include <vector>

namespace cgv2 {

struct GovernorConfig {
  // PSI thresholds.  Defaults are expressed as percentages.
  FixedQ32 softThrottleThreshold =
      FixedQ32::fromPercentHundredths(1000U);  // 10.00%
  FixedQ32 reclaimSomeThreshold =
      FixedQ32::fromPercentHundredths(2000U);  // 20.00%
  FixedQ32 reclaimFullThreshold =
      FixedQ32::fromPercentHundredths(500U);  // 5.00%
  FixedQ32 oomFullThreshold =
      FixedQ32::fromPercentHundredths(5000U);  // 50.00%

  // Pressure score weights.
  FixedQ32 memorySomeWeight = FixedQ32::fromInteger(1U);
  FixedQ32 memoryFullWeight = FixedQ32::fromInteger(4U);
  FixedQ32 cpuSomeWeight = FixedQ32::fromFraction(1U, 4U);
  FixedQ32 cpuFullWeight = FixedQ32::fromFraction(1U, 4U);
  FixedQ32 ioSomeWeight = FixedQ32::fromFraction(1U, 4U);
  FixedQ32 ioFullWeight = FixedQ32::fromFraction(1U, 4U);

  Bytes pageSize = kDefaultPageSize;

  // Throttle limits never fall below these fractions.
  FixedQ32 minimumCpuFraction = FixedQ32::fromFraction(1U, 10U);
  FixedQ32 minimumIoFraction = FixedQ32::fromFraction(1U, 10U);
};

struct PressureAssessment {
  Node* node = nullptr;
  PressureState state = PressureState::Normal;
  FixedQ32 score;
  Bytes effectiveMin = 0U;
  Bytes effectiveLow = 0U;
  Bytes reclaimableBytes = 0U;
  Bytes reclaimableAboveLow = 0U;
  Bytes targetBytes = 0U;
  bool atMax = false;
  bool atHigh = false;
};

struct ThrottleAdvice {
  FixedQ32 cpuMaxFraction = FixedQ32::fromInteger(1U);
  FixedQ32 ioMaxFraction = FixedQ32::fromInteger(1U);
};

struct Decision {
  PressureState state = PressureState::Normal;
  FixedQ32 pressureScore;
  ReclaimPlan reclaim;
  ThrottleAdvice throttle;
  OomPlan oom;
  std::vector<PressureAssessment> assessments;
};

class Governor {
 public:
  explicit Governor(GovernorConfig config = GovernorConfig());

  const GovernorConfig& config() const noexcept { return config_; }

  // Computes a decision without mutating cached node state.
  Decision evaluate(Node* root) const;

  // evaluate() plus publication of each node's pressure state.
  Decision step(Node* root);

 private:
  GovernorConfig config_;
};

}  // namespace cgv2
