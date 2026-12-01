#include "cgv2/protection.hpp"

#include "cgv2/fixed_point.hpp"

#include <algorithm>

namespace cgv2 {
namespace {

Bytes saturatingAdd(Bytes lhs, Bytes rhs) noexcept {
  if (lhs > kU64Max - rhs) {
    return kU64Max;
  }
  return lhs + rhs;
}

Bytes effectiveValue(Bytes parentEffective, Bytes parentDirectUsage,
                     Bytes setting, Bytes siblingsSum) noexcept {
  if (setting == 0U) {
    return 0U;
  }
  const Bytes quota = parentEffective >= parentDirectUsage
                          ? parentEffective - parentDirectUsage
                          : 0U;
  if (siblingsSum == 0U) {
    return 0U;
  }
  if (siblingsSum <= quota) {
    return setting;
  }
  return saturatingMulDiv(setting, quota, siblingsSum);
}

}  // namespace

Bytes apportionProtection(Bytes quota, Bytes setting,
                          Bytes siblingsSum) noexcept {
  return effectiveValue(quota, 0U, setting, siblingsSum);
}

EffectiveProtection effectiveProtection(const Node& node) {
  EffectiveProtection result;
  result.configuredMin = node.memoryMin();
  result.configuredLow = node.memoryLow();

  const Node* parent = node.parent();
  if (parent == nullptr) {
    result.effectiveMin = result.configuredMin;
    result.effectiveLow = result.configuredLow;
    return result;
  }

  const EffectiveProtection parentProtection = effectiveProtection(*parent);
  Bytes siblingsMin = 0U;
  Bytes siblingsLow = 0U;
  for (const std::unique_ptr<Node>& sibling : parent->children()) {
    siblingsMin = saturatingAdd(siblingsMin, sibling->memoryMin());
    siblingsLow = saturatingAdd(siblingsLow, sibling->memoryLow());
  }

  result.effectiveMin =
      effectiveValue(parentProtection.effectiveMin, parent->directUsage(),
                     result.configuredMin, siblingsMin);
  result.effectiveLow =
      effectiveValue(parentProtection.effectiveLow, parent->directUsage(),
                     result.configuredLow, siblingsLow);
  return result;
}

}  // namespace cgv2
