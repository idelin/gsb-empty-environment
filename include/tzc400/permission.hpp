#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "tzc400/model.hpp"

namespace tzc400 {

// A maximal physical-address interval with constant region-hit state.
// Bounds are inclusive and always within the configured address space.
struct Segment {
    uint64_t start = 0u;
    uint64_t end = 0u;
    // Bit r (1..8) set means region r actively covers this segment on the
    // corresponding filter; element 0 holds the mask for filter 0, etc.
    std::array<uint16_t, kMaxFilters> hit_masks{};
};

// Discrete interval permission table covering the whole physical address
// space, built once per filter according to TZC-400 region hit semantics.
class PermissionTable {
public:
    static PermissionTable build(const TzcModel &model, Report &report);

    const std::vector<Segment> &segments() const { return segments_; }

    // Finds the segment containing address (address must be in the space).
    const Segment &segment_at(uint64_t address) const;

    // Hardware conflict check: more than one of regions 1..8 actively covers
    // the segment on the same filter. Reported pairs include the two lowest
    // colliding region indices together with the offending address range.
    bool has_conflict() const { return has_conflict_; }

    // Resolves the final allow/deny decision for one transaction.
    // Gate-keeper closure and region overlap conflicts fail closed.
    Decision decide(uint64_t address, uint32_t filter, SecurityState security,
                    AccessKind access, uint32_t nsaid) const;

    const TzcModel &model() const { return model_; }

    explicit PermissionTable(TzcModel model) : model_(std::move(model)) {}

private:
    TzcModel model_;
    std::vector<Segment> segments_;
    bool has_conflict_ = false;
};

} // namespace tzc400
