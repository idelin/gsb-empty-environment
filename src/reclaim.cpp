#include "cgv2/reclaim.hpp"

#include "cgv2/protection.hpp"

#include <algorithm>
#include <cstddef>
#include <map>
#include <string>
#include <vector>

namespace cgv2 {
namespace {

Bytes saturatingAdd(Bytes lhs, Bytes rhs) noexcept {
  if (lhs > kU64Max - rhs) {
    return kU64Max;
  }
  return lhs + rhs;
}

Pages ceilPages(Bytes bytes, Bytes pageSize) noexcept {
  const Pages quotient = bytes / pageSize;
  const Bytes remainder = bytes % pageSize;
  return remainder == 0U ? quotient : quotient + 1U;
}

// Top-down allocator.  Every node keeps an explicit floor equal to its
// effective memory.low (first pass) or memory.min (second pass), so an
// intermediate cgroup can never be reclaimed below its own protection even
// when the allocation is finally charged to descendants.
class ReclaimAllocator {
 public:
  Bytes allocate(Node* node, Bytes need, bool allowBelowLow) {
    if (need == 0U) {
      return 0U;
    }
    const Bytes room = available(node, allowBelowLow);
    const Bytes amount = std::min(need, room);
    if (amount == 0U) {
      return 0U;
    }
    if (node->isLeaf()) {
      allocated_[node] += amount;
      return amount;
    }

    Bytes remaining = amount;
    while (remaining != 0U) {
      const Bytes start = remaining;
      Bytes capacitySum = 0U;

      const Bytes directCapacity = directAvailable(node);
      capacitySum = saturatingAdd(capacitySum, directCapacity);
      for (const std::unique_ptr<Node>& child : node->children()) {
        capacitySum = saturatingAdd(capacitySum,
                                    available(child.get(), allowBelowLow));
      }
      if (capacitySum == 0U) {
        break;
      }

      if (directCapacity != 0U) {
        const Bytes share =
            std::min(std::min(saturatingMulDiv(start, directCapacity,
                                               capacitySum),
                              directCapacity),
                     remaining);
        directAllocated_[node] += share;
        remaining -= share;
      }
      for (const std::unique_ptr<Node>& child : node->children()) {
        if (remaining == 0U) {
          break;
        }
        const Bytes capacity = available(child.get(), allowBelowLow);
        if (capacity == 0U) {
          continue;
        }
        const Bytes share =
            std::min(std::min(saturatingMulDiv(start, capacity,
                                               capacitySum),
                              capacity),
                     remaining);
        const Bytes granted = allocate(child.get(), share, allowBelowLow);
        remaining -= granted;
      }

      // Integer-division remainders and protected children are handled by a
      // deterministic second sweep over the still-available capacity.
      if (remaining != 0U) {
        const Bytes directNow = directAvailable(node);
        if (directNow != 0U) {
          const Bytes extra = std::min(remaining, directNow);
          directAllocated_[node] += extra;
          remaining -= extra;
        }
        for (const std::unique_ptr<Node>& child : node->children()) {
          if (remaining == 0U) {
            break;
          }
          const Bytes capacity = available(child.get(), allowBelowLow);
          if (capacity == 0U) {
            continue;
          }
          const Bytes extra = std::min(remaining, capacity);
          const Bytes granted = allocate(child.get(), extra, allowBelowLow);
          remaining -= granted;
        }
      }
      if (remaining == start) {
        break;
      }
    }

    const Bytes granted = amount - remaining;
    allocated_[node] += granted;
    return granted;
  }

  Bytes allocatedAt(Node* node) const {
    const auto found = allocated_.find(node);
    return found == allocated_.end() ? 0U : found->second;
  }

  Bytes directAllocatedAt(Node* node) const {
    const auto found = directAllocated_.find(node);
    return found == directAllocated_.end() ? 0U : found->second;
  }

 private:
  Bytes usedAt(Node* node) const { return allocatedAt(node); }

  Bytes directUsedAt(Node* node) const { return directAllocatedAt(node); }

  Bytes directAvailable(Node* node) const {
    const Bytes direct = node->directUsage();
    const Bytes used = directUsedAt(node);
    return used >= direct ? 0U : direct - used;
  }

  Bytes floorFor(Node* node, bool allowBelowLow) const {
    const EffectiveProtection protection = effectiveProtection(*node);
    const Bytes floor =
        allowBelowLow
            ? protection.effectiveMin
            : std::max(protection.effectiveMin, protection.effectiveLow);
    return std::min(floor, node->current());
  }

  Bytes available(Node* node, bool allowBelowLow) const {
    const Bytes current = node->current();
    const Bytes used = usedAt(node);
    if (used >= current) {
      return 0U;
    }
    const Bytes room = current - used;
    const Bytes floor = floorFor(node, allowBelowLow);
    return room > floor ? room - floor : 0U;
  }

  std::map<Node*, Bytes> allocated_;
  std::map<Node*, Bytes> directAllocated_;
};

void collectSlices(Node* node, const ReclaimAllocator& allocator,
                   Bytes pageSize, std::vector<ReclaimSlice>& slices) {
  const Bytes bytes = node->isLeaf() ? allocator.allocatedAt(node)
                                     : allocator.directAllocatedAt(node);
  if (bytes != 0U) {
    ReclaimSlice slice;
    slice.node = node;
    slice.bytes = bytes;
    slice.pages = ceilPages(bytes, pageSize);
    slices.push_back(slice);
  }
  for (const std::unique_ptr<Node>& child : node->children()) {
    collectSlices(child.get(), allocator, pageSize, slices);
  }
}

}  // namespace

ReclaimPlan buildReclaimPlan(Node* scope, Bytes targetBytes, Bytes pageSize) {
  if (scope == nullptr) {
    throw HierarchyError("buildReclaimPlan: null scope");
  }
  if (pageSize == 0U) {
    throw HierarchyError("buildReclaimPlan: page size must be non-zero");
  }

  ReclaimPlan plan;
  plan.targetBytes = targetBytes;
  plan.targetPages = ceilPages(targetBytes, pageSize);
  if (targetBytes == 0U) {
    return plan;
  }

  ReclaimAllocator allocator;
  const Bytes firstPass = allocator.allocate(scope, targetBytes, false);
  const Bytes remaining = targetBytes - firstPass;
  if (remaining != 0U) {
    allocator.allocate(scope, remaining, true);
  }

  plan.allocatedBytes = allocator.allocatedAt(scope);
  plan.allocatedPages = ceilPages(plan.allocatedBytes, pageSize);
  collectSlices(scope, allocator, pageSize, plan.slices);

  std::sort(plan.slices.begin(), plan.slices.end(),
            [](const ReclaimSlice& lhs, const ReclaimSlice& rhs) {
              const std::string lhsPath = makeNodePath(*lhs.node);
              const std::string rhsPath = makeNodePath(*rhs.node);
              if (lhsPath != rhsPath) {
                return lhsPath < rhsPath;
              }
              return lhs.bytes > rhs.bytes;
            });
  return plan;
}

}  // namespace cgv2
