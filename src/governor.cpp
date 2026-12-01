#include "cgv2/governor.hpp"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace cgv2 {
namespace {

bool isPressureState(PressureState state) noexcept {
  return state == PressureState::Reclaim || state == PressureState::Oom;
}

Bytes saturatingByteAdd(Bytes lhs, Bytes rhs) noexcept {
  if (lhs > kU64Max - rhs) {
    return kU64Max;
  }
  return lhs + rhs;
}

Pages saturatingPageAdd(Pages lhs, Pages rhs) noexcept {
  if (lhs > kU64Max - rhs) {
    return kU64Max;
  }
  return lhs + rhs;
}

FixedQ32 pressureScore(const PressureSnapshot& snapshot,
                       const GovernorConfig& config) noexcept {
  const PsiAverages& cpu = snapshot.cpu;
  const PsiAverages& memory = snapshot.memory;
  const PsiAverages& io = snapshot.io;

  FixedQ32 score;
  score = FixedQ32::add(
      score, FixedQ32::mul(cpu.someAvg10, config.cpuSomeWeight));
  score = FixedQ32::add(
      score, FixedQ32::mul(cpu.fullAvg10, config.cpuFullWeight));
  score = FixedQ32::add(
      score, FixedQ32::mul(memory.someAvg10, config.memorySomeWeight));
  score = FixedQ32::add(
      score, FixedQ32::mul(memory.fullAvg10, config.memoryFullWeight));
  score = FixedQ32::add(
      score, FixedQ32::mul(io.someAvg10, config.ioSomeWeight));
  score =
      FixedQ32::add(score, FixedQ32::mul(io.fullAvg10, config.ioFullWeight));
  return score;
}

FixedQ32 throttleLimit(FixedQ32 pressure, FixedQ32 floor) noexcept {
  const std::uint64_t raw = pressure.raw();
  const std::uint64_t denominator =
      raw > kU64Max - FixedQ32::kOne ? kU64Max : FixedQ32::kOne + raw;
  FixedQ32 limit = FixedQ32::fromFraction(FixedQ32::kOne, denominator);
  limit = FixedQ32::min(limit, FixedQ32::fromInteger(1U));
  return FixedQ32::max(floor, limit);
}

PressureAssessment assessNode(Node& node, const GovernorConfig& config) {
  PressureAssessment assessment;
  assessment.node = &node;
  const EffectiveProtection protection = effectiveProtection(node);
  assessment.effectiveMin = protection.effectiveMin;
  assessment.effectiveLow = protection.effectiveLow;
  assessment.score = pressureScore(node.psi(), config);

  const Bytes current = node.current();
  const Bytes hardFloor = std::min(protection.effectiveMin, current);
  const Bytes lowFloor =
      std::min(std::max(protection.effectiveMin, protection.effectiveLow),
               current);
  assessment.reclaimableBytes = current - hardFloor;
  assessment.reclaimableAboveLow = current - lowFloor;

  const Bytes maxValue = node.memoryMax();
  const Bytes highValue = node.memoryHigh();
  assessment.atMax = maxValue != kUnlimited && current >= maxValue;
  assessment.atHigh = highValue != kUnlimited && current >= highValue;

  const PsiAverages& memory = node.psi().memory;
  if (assessment.atMax &&
      (assessment.reclaimableBytes == 0U ||
       memory.fullAvg10 >= config.oomFullThreshold)) {
    assessment.state = PressureState::Oom;
  } else if (assessment.atMax || assessment.atHigh ||
             memory.fullAvg10 >= config.reclaimFullThreshold ||
             memory.someAvg10 >= config.reclaimSomeThreshold) {
    assessment.state = PressureState::Reclaim;
  } else {
    FixedQ32 peak = FixedQ32::max(memory.someAvg10, memory.fullAvg10);
    peak = FixedQ32::max(peak, node.psi().cpu.someAvg10);
    peak = FixedQ32::max(peak, node.psi().cpu.fullAvg10);
    peak = FixedQ32::max(peak, node.psi().io.someAvg10);
    peak = FixedQ32::max(peak, node.psi().io.fullAvg10);
    assessment.state = peak >= config.softThrottleThreshold
                           ? PressureState::SoftThrottle
                           : PressureState::Normal;
  }

  if (assessment.state == PressureState::Reclaim ||
      assessment.state == PressureState::Oom) {
    Bytes target = 0U;
    if (assessment.atMax) {
      target = assessment.reclaimableBytes;
    } else if (assessment.atHigh) {
      target = current - std::min(highValue, current);
    } else {
      const FixedQ32 fraction =
          FixedQ32::max(memory.someAvg10, memory.fullAvg10);
      target = fraction.apply(assessment.reclaimableBytes);
    }
    assessment.targetBytes = std::min(target, assessment.reclaimableBytes);
  }
  return assessment;
}

}  // namespace

Governor::Governor(GovernorConfig config) : config_(config) {
  if (config_.pageSize == 0U) {
    throw HierarchyError("Governor: page size must be non-zero");
  }
}

Decision Governor::evaluate(Node* root) const {
  if (root == nullptr) {
    throw HierarchyError("Governor::evaluate: null root");
  }

  Decision decision;
  std::unordered_map<const Node*, PressureState> states;
  std::unordered_map<const Node*, std::size_t> indices;

  std::function<void(Node&)> visit = [&](Node& node) {
    const PressureAssessment assessment = assessNode(node, config_);
    indices.emplace(&node, decision.assessments.size());
    states.emplace(&node, assessment.state);
    decision.assessments.push_back(assessment);

    if (assessment.state > decision.state) {
      decision.state = assessment.state;
      decision.pressureScore = assessment.score;
    } else if (assessment.state == decision.state &&
               assessment.score > decision.pressureScore) {
      decision.pressureScore = assessment.score;
    }

    for (const std::unique_ptr<Node>& child : node.children()) {
      visit(*child);
    }
  };
  visit(*root);

  std::vector<Node*> reclaimScopes;
  std::vector<Node*> oomScopes;
  for (const PressureAssessment& assessment : decision.assessments) {
    bool pressuredAncestor = false;
    bool oomAncestor = false;
    for (const Node* ancestor = assessment.node->parent(); ancestor != nullptr;
         ancestor = ancestor->parent()) {
      const auto found = states.find(ancestor);
      if (found == states.end()) {
        continue;
      }
      if (isPressureState(found->second)) {
        pressuredAncestor = true;
      }
      if (found->second == PressureState::Oom) {
        oomAncestor = true;
      }
    }
    if (assessment.state == PressureState::Reclaim && !pressuredAncestor) {
      reclaimScopes.push_back(assessment.node);
    }
    if (assessment.state == PressureState::Oom && !oomAncestor) {
      oomScopes.push_back(assessment.node);
    }
  }

  auto mergePlan = [&](const ReclaimPlan& plan) {
    decision.reclaim.targetBytes = saturatingByteAdd(
        decision.reclaim.targetBytes, plan.targetBytes);
    decision.reclaim.targetPages = saturatingPageAdd(
        decision.reclaim.targetPages, plan.targetPages);
    decision.reclaim.allocatedBytes = saturatingByteAdd(
        decision.reclaim.allocatedBytes, plan.allocatedBytes);
    decision.reclaim.allocatedPages = saturatingPageAdd(
        decision.reclaim.allocatedPages, plan.allocatedPages);
    decision.reclaim.slices.insert(decision.reclaim.slices.end(),
                                  plan.slices.begin(), plan.slices.end());
  };

  if (decision.state == PressureState::Oom) {
    for (Node* scope : oomScopes) {
      const auto index = indices.find(scope);
      if (index == indices.end()) {
        continue;
      }
      const PressureAssessment& assessment =
          decision.assessments[index->second];
      if (assessment.targetBytes != 0U) {
        mergePlan(buildReclaimPlan(scope, assessment.targetBytes,
                                   config_.pageSize));
      }
    }

    std::vector<Node*> killScopes;
    for (Node* scope : oomScopes) {
      if (scope->subtreeProcessCount() != 0U) {
        killScopes.push_back(scope);
      }
    }
    if (killScopes.empty()) {
      killScopes = oomScopes;
    }
    if (!killScopes.empty()) {
      Node* chosen = killScopes.front();
      for (Node* candidate : killScopes) {
        if (indices.find(candidate) == indices.end()) {
          continue;
        }
        if (indices.find(chosen) == indices.end()) {
          chosen = candidate;
          continue;
        }
        const PressureAssessment& candidateAssessment =
            decision.assessments[indices.at(candidate)];
        const PressureAssessment& chosenAssessment =
            decision.assessments[indices.at(chosen)];
        const std::string candidatePath = makeNodePath(*candidate);
        const std::string chosenPath = makeNodePath(*chosen);
        if (candidateAssessment.score > chosenAssessment.score ||
            (candidateAssessment.score == chosenAssessment.score &&
             candidatePath < chosenPath)) {
          chosen = candidate;
        }
      }
      if (chosen->subtreeProcessCount() != 0U) {
        decision.oom = selectOomVictims(*chosen);
      }
    }
  } else if (decision.state == PressureState::Reclaim) {
    for (Node* scope : reclaimScopes) {
      const auto index = indices.find(scope);
      if (index == indices.end()) {
        continue;
      }
      const PressureAssessment& assessment =
          decision.assessments[index->second];
      if (assessment.targetBytes != 0U) {
        mergePlan(buildReclaimPlan(scope, assessment.targetBytes,
                                   config_.pageSize));
      }
    }
  }

  if (!decision.reclaim.slices.empty()) {
    std::sort(decision.reclaim.slices.begin(), decision.reclaim.slices.end(),
              [](const ReclaimSlice& lhs, const ReclaimSlice& rhs) {
                const std::string lhsPath = makeNodePath(*lhs.node);
                const std::string rhsPath = makeNodePath(*rhs.node);
                if (lhsPath != rhsPath) {
                  return lhsPath < rhsPath;
                }
                return lhs.bytes > rhs.bytes;
              });
  }

  Node* worstNode = nullptr;
  FixedQ32 worstScore;
  for (const PressureAssessment& assessment : decision.assessments) {
    if (assessment.state != decision.state) {
      continue;
    }
    if (worstNode == nullptr || assessment.score > worstScore ||
        (assessment.score == worstScore &&
         makeNodePath(*assessment.node) < makeNodePath(*worstNode))) {
      worstNode = assessment.node;
      worstScore = assessment.score;
    }
  }
  if (worstNode == nullptr) {
    worstNode = root;
  }
  if (decision.state != PressureState::Normal) {
    const PressureSnapshot& pressure = worstNode->psi();
    decision.throttle.cpuMaxFraction =
        throttleLimit(FixedQ32::add(pressure.cpu.someAvg10,
                                    pressure.cpu.fullAvg10),
                      config_.minimumCpuFraction);
    decision.throttle.ioMaxFraction =
        throttleLimit(FixedQ32::add(pressure.io.someAvg10,
                                    pressure.io.fullAvg10),
                      config_.minimumIoFraction);
  }
  return decision;
}

Decision Governor::step(Node* root) {
  Decision decision = evaluate(root);
  for (const PressureAssessment& assessment : decision.assessments) {
    assessment.node->pressureState_ = assessment.state;
  }
  return decision;
}

}  // namespace cgv2
