#include "memplan/memory_planner.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <limits>
#include <numeric>
#include <sstream>
#include <unordered_map>

namespace memplan {
namespace {

constexpr std::uint64_t kInfinity = std::numeric_limits<std::uint64_t>::max();

struct HalfInterval {
    std::uint64_t lo = 0;  // Inclusive.
    std::uint64_t hi = 0;  // Exclusive; hi == kInfinity denotes the open tail.
};

struct AlignConstraint {
    std::uint64_t mod = 1;
    std::uint64_t rem = 0;  // offset % mod == rem
};

struct Group {
    std::vector<std::size_t> members;
    std::uint64_t size = 0;
    AlignConstraint constraint;
    int birth = 0;
    int death = 0;
    bool pinned = false;
    std::size_t order = 0;  // Deterministic tie breaker (first member index).
};

struct PlacedBlock {
    HalfInterval interval;
    int birth = 0;
    int death = 0;
    bool pinned = false;
};

bool is_power_of_two(std::uint64_t value) {
    return value != 0 && (value & (value - 1)) == 0;
}

// Smallest x >= lo with x % mod == rem (mod is a power of two, rem < mod).
std::uint64_t next_phase(std::uint64_t lo, std::uint64_t mod, std::uint64_t rem) {
    const std::uint64_t current = lo % mod;
    if (current <= rem) {
        return lo + (rem - current);
    }
    return lo + (mod - current + rem);
}

struct Dsu {
    explicit Dsu(std::size_t count) : parent(count) {
        std::iota(parent.begin(), parent.end(), std::size_t{0});
    }
    std::size_t find(std::size_t x) {
        while (parent[x] != x) {
            parent[x] = parent[parent[x]];
            x = parent[x];
        }
        return x;
    }
    void unite(std::size_t a, std::size_t b) {
        a = find(a);
        b = find(b);
        if (a != b) {
            parent[b] = a;
        }
    }
    std::vector<std::size_t> parent;
};

struct Context {
    std::vector<TensorSpec> tensors;
    std::unordered_map<std::string, std::size_t> index_of;
    std::vector<int> view_parent;  // -1 when not a view.
    std::vector<int> effective_death;
    std::vector<int> max_view_death;  // Max death_op of strict view descendants.
    std::vector<std::uint64_t> abs_view_offset;
    std::vector<std::size_t> view_root;
};

// Structural validation. An empty error means the specification is well-formed;
// an unsafe in-place request is not a structural error and is handled later.
std::string validate_structure(const std::vector<TensorSpec>& tensors) {
    if (tensors.empty()) {
        return "empty tensor list";
    }
    std::unordered_map<std::string, std::size_t> index_of;
    index_of.reserve(tensors.size());
    for (std::size_t i = 0; i < tensors.size(); ++i) {
        const TensorSpec& tensor = tensors[i];
        if (tensor.id.empty()) {
            return "tensor at index " + std::to_string(i) + " has empty id";
        }
        if (index_of.count(tensor.id) != 0) {
            return "duplicate tensor id '" + tensor.id + "'";
        }
        if (tensor.size_bytes == 0) {
            return "tensor '" + tensor.id + "' has zero size";
        }
        if (!is_power_of_two(tensor.alignment)) {
            return "tensor '" + tensor.id + "' alignment must be a non-zero power of two";
        }
        if (tensor.birth_op > tensor.death_op) {
            return "tensor '" + tensor.id + "' has birth_op greater than death_op";
        }
        index_of.emplace(tensor.id, i);
    }

    for (const TensorSpec& tensor : tensors) {
        if (tensor.has_view) {
            const auto found = index_of.find(tensor.view.parent_id);
            if (found == index_of.end()) {
                return "view '" + tensor.id + "' references unknown parent '" +
                       tensor.view.parent_id + "'";
            }
            if (found->second == index_of.at(tensor.id)) {
                return "view '" + tensor.id + "' cannot reference itself";
            }
        }
        if (!tensor.in_place_of.empty()) {
            const auto found = index_of.find(tensor.in_place_of);
            if (found == index_of.end()) {
                return "in-place tensor '" + tensor.id +
                       "' references unknown source '" + tensor.in_place_of + "'";
            }
        }
    }

    std::vector<int> view_parent(tensors.size(), -1);
    for (std::size_t i = 0; i < tensors.size(); ++i) {
        if (tensors[i].has_view) {
            view_parent[i] = static_cast<int>(index_of.at(tensors[i].view.parent_id));
        }
    }

    // View forest cycle detection (0 = unvisited, 1 = on stack, 2 = done).
    std::vector<int> color(tensors.size(), 0);
    for (std::size_t start = 0; start < tensors.size(); ++start) {
        std::size_t cursor = start;
        while (true) {
            if (color[cursor] == 1) {
                return "view chain containing '" + tensors[cursor].id + "' contains a cycle";
            }
            if (color[cursor] == 2) {
                break;
            }
            color[cursor] = 1;
            const int parent = view_parent[cursor];
            if (parent < 0) {
                break;
            }
            cursor = static_cast<std::size_t>(parent);
        }
        cursor = start;
        while (color[cursor] == 1) {
            color[cursor] = 2;
            const int parent = view_parent[cursor];
            if (parent < 0) {
                break;
            }
            cursor = static_cast<std::size_t>(parent);
        }
    }

    // Every view chain must terminate at a concrete (non-view) tensor.
    for (std::size_t i = 0; i < tensors.size(); ++i) {
        if (!tensors[i].has_view) {
            continue;
        }
        std::size_t cursor = i;
        std::size_t hops = 0;
        while (tensors[cursor].has_view) {
            cursor = static_cast<std::size_t>(view_parent[cursor]);
            ++hops;
            if (hops > tensors.size()) {
                return "view chain from '" + tensors[i].id + "' has no concrete root";
            }
        }
    }

    for (const TensorSpec& tensor : tensors) {
        if (tensor.in_place_of.empty()) {
            continue;
        }
        const std::size_t source = index_of.at(tensor.in_place_of);
        if (tensor.has_view || tensors[source].has_view) {
            return "in-place pair ('" + tensor.id + "', '" + tensor.in_place_of +
                   "') may not involve views";
        }
        if (tensor.pinned || tensors[source].pinned) {
            return "in-place pair ('" + tensor.id + "', '" + tensor.in_place_of +
                   "') may not involve pinned tensors";
        }
        if (tensor.size_bytes != tensors[source].size_bytes) {
            return "in-place pair ('" + tensor.id + "', '" + tensor.in_place_of +
                   "') requires equal sizes";
        }
    }
    return "";
}

// Derives view metadata: subtree-max effective deaths, strict-view descendant
// max death, absolute relative offsets and concrete view roots.
std::string build_view_metadata(Context* ctx) {
    const std::size_t count = ctx->tensors.size();
    ctx->view_parent.assign(count, -1);
    std::vector<std::vector<std::size_t>> children(count);
    for (std::size_t i = 0; i < count; ++i) {
        if (ctx->tensors[i].has_view) {
            const std::size_t parent = ctx->index_of.at(ctx->tensors[i].view.parent_id);
            ctx->view_parent[i] = static_cast<int>(parent);
            children[parent].push_back(i);
        }
    }

    ctx->effective_death.assign(count, 0);
    ctx->max_view_death.assign(count, std::numeric_limits<int>::min());
    ctx->abs_view_offset.assign(count, 0);
    ctx->view_root.assign(count, 0);

    std::function<void(std::size_t)> dfs = [&](std::size_t node) {
        int death = ctx->tensors[node].death_op;
        int view_death = std::numeric_limits<int>::min();

        // Resolve this node's absolute view offset before descending so that
        // children never observe an uninitialized parent offset.
        if (ctx->view_parent[node] >= 0) {
            const std::size_t parent = static_cast<std::size_t>(ctx->view_parent[node]);
            ctx->view_root[node] = ctx->view_root[parent];
            ctx->abs_view_offset[node] =
                ctx->abs_view_offset[parent] + ctx->tensors[node].view.rel_offset;
        } else {
            ctx->view_root[node] = node;
        }

        for (const std::size_t child : children[node]) {
            dfs(child);
            death = std::max(death, ctx->effective_death[child]);
            if (ctx->tensors[child].has_view) {
                view_death = std::max(view_death, ctx->tensors[child].death_op);
            }
            view_death = std::max(view_death, ctx->max_view_death[child]);
        }
        ctx->effective_death[node] = death;
        ctx->max_view_death[node] = view_death;
    };

    for (std::size_t i = 0; i < count; ++i) {
        if (ctx->view_parent[i] < 0) {
            dfs(i);
        }
    }

    for (std::size_t i = 0; i < count; ++i) {
        if (!ctx->tensors[i].has_view) {
            continue;
        }
        const TensorSpec& view = ctx->tensors[i];
        const std::size_t root = ctx->view_root[i];
        const std::uint64_t begin = ctx->abs_view_offset[i];
        const std::uint64_t end = begin + view.size_bytes;
        if (begin > ctx->tensors[root].size_bytes ||
            end > ctx->tensors[root].size_bytes) {
            return "view '" + view.id + "' extends beyond root tensor '" +
                   ctx->tensors[root].id + "' allocation";
        }
        if (begin % view.alignment != 0) {
            return "view '" + view.id + "' relative offset does not satisfy its alignment";
        }
    }
    return "";
}

bool tensor_alive_at(const Context& ctx, std::size_t index, int op) {
    return ctx.tensors[index].birth_op <= op && op <= ctx.effective_death[index];
}

struct InPlaceDecision {
    std::size_t output = 0;
    std::size_t source = 0;
    bool accepted = false;
    std::string reason;
};

// Validates every in-place request. Acceptance requires the source to be alive
// at the rewrite op with no other live tensor and no derived view still alive.
std::vector<InPlaceDecision> decide_in_place(const Context& ctx) {
    std::vector<InPlaceDecision> decisions;
    std::unordered_map<std::size_t, std::size_t> source_owner;
    for (std::size_t out = 0; out < ctx.tensors.size(); ++out) {
        const std::string& source_id = ctx.tensors[out].in_place_of;
        if (source_id.empty()) {
            continue;
        }
        const std::size_t source = ctx.index_of.at(source_id);
        const int op = ctx.tensors[out].birth_op;
        InPlaceDecision decision;
        decision.output = out;
        decision.source = source;

        const auto reject = [&](std::string reason) {
            decision.accepted = false;
            decision.reason = std::move(reason);
            decisions.push_back(decision);
        };

        if (!tensor_alive_at(ctx, source, op)) {
            reject("source '" + source_id + "' is not alive at rewrite op " +
                   std::to_string(op));
            continue;
        }
        if (ctx.max_view_death[source] >= op) {
            reject("source '" + source_id +
                   "' has a derived view still alive at rewrite op " + std::to_string(op));
            continue;
        }
        bool other_consumer = false;
        for (std::size_t other = 0; other < ctx.tensors.size(); ++other) {
            if (other == source || other == out) {
                continue;
            }
            if (ctx.tensors[other].pinned) {
                continue;  // Pinned storage is independent reserved memory.
            }
            if (ctx.view_root[other] == ctx.view_root[source]) {
                continue;  // Views of the source alias it instead of consuming it.
            }
            if (tensor_alive_at(ctx, other, op)) {
                other_consumer = true;
                break;
            }
        }
        if (other_consumer) {
            reject("source '" + source_id +
                   "' has another live tensor at rewrite op " + std::to_string(op));
            continue;
        }
        const auto owned = source_owner.find(source);
        if (owned != source_owner.end() && owned->second != out) {
            reject("source '" + source_id + "' already aliases another in-place output");
            continue;
        }
        decision.accepted = true;
        source_owner[source] = out;
        decisions.push_back(decision);
    }
    return decisions;
}

// Merge two modular alignment constraints; returns false when incompatible.
bool combine_constraints(AlignConstraint* accumulated, const AlignConstraint& incoming) {
    const std::uint64_t gcd = std::min(accumulated->mod, incoming.mod);
    if (accumulated->rem % gcd != incoming.rem % gcd) {
        return false;
    }
    if (incoming.mod > accumulated->mod) {
        *accumulated = incoming;
    }
    return true;
}

struct BuiltGroups {
    std::vector<Group> groups;
    std::vector<std::size_t> tensor_group;
    std::string error;
};

// Forms ownership groups: every view chain is one group, and every accepted
// in-place pair merges source and output. Groups carry the merged alignment
// constraints and the union lifetime of all members.
BuiltGroups build_groups(const Context& ctx,
                         const std::vector<InPlaceDecision>& decisions) {
    const std::size_t count = ctx.tensors.size();
    Dsu dsu(count);
    for (std::size_t i = 0; i < count; ++i) {
        if (ctx.view_parent[i] >= 0) {
            dsu.unite(ctx.view_root[i], i);
        }
    }
    for (const InPlaceDecision& decision : decisions) {
        if (decision.accepted) {
            dsu.unite(decision.source, decision.output);
        }
    }

    std::unordered_map<std::size_t, std::size_t> root_to_group;
    std::vector<std::size_t> tensor_group(count, 0);
    std::vector<Group> groups;

    for (std::size_t i = 0; i < count; ++i) {
        const std::size_t root = dsu.find(i);
        auto [it, inserted] = root_to_group.emplace(root, groups.size());
        if (inserted) {
            Group group;
            group.order = root;
            groups.push_back(std::move(group));
        }
        tensor_group[i] = it->second;
        groups[it->second].members.push_back(i);
    }

    for (Group& group : groups) {
        group.birth = std::numeric_limits<int>::max();
        group.death = std::numeric_limits<int>::min();
        group.constraint = AlignConstraint{1, 0};

        for (const std::size_t member : group.members) {
            const TensorSpec& tensor = ctx.tensors[member];
            group.birth = std::min(group.birth, tensor.birth_op);
            group.death = std::max(group.death, ctx.effective_death[member]);
            if (tensor.pinned) {
                group.pinned = true;
            }

            AlignConstraint member_constraint;
            if (tensor.has_view) {
                member_constraint.mod = tensor.alignment;
                member_constraint.rem = ctx.abs_view_offset[member] % tensor.alignment;
            } else {
                member_constraint.mod = tensor.alignment;
                member_constraint.rem = 0;
            }
            if (!combine_constraints(&group.constraint, member_constraint)) {
                BuiltGroups failed;
                failed.error = "incompatible alignment constraints in group of '" +
                               tensor.id + "'";
                return failed;
            }
        }

        group.size = 0;
        for (const std::size_t member : group.members) {
            if (!ctx.tensors[member].has_view) {
                group.size = std::max(group.size, ctx.tensors[member].size_bytes);
            }
        }
        for (const std::size_t member : group.members) {
            const std::uint64_t begin = ctx.abs_view_offset[member];
            if (begin + ctx.tensors[member].size_bytes > group.size) {
                BuiltGroups failed;
                failed.error = "member '" + ctx.tensors[member].id +
                               "' extends beyond its ownership group allocation";
                return failed;
            }
        }
    }
    return BuiltGroups{std::move(groups), std::move(tensor_group), ""};
}

bool intervals_intersect(const HalfInterval& a, const HalfInterval& b) {
    return a.lo < b.hi && b.lo < a.hi;
}

bool lifetimes_overlap(int birth_a, int death_a, int birth_b, int death_b) {
    return birth_a <= death_b && birth_b <= death_a;
}

// Returns true when an existing block forbids placing the candidate group.
bool block_conflicts(const PlacedBlock& block, const Group& candidate) {
    if (block.pinned || candidate.pinned) {
        return true;  // Pinned storage is never reusable by anyone else.
    }
    return lifetimes_overlap(block.birth, block.death, candidate.birth, candidate.death);
}

std::vector<HalfInterval> merge_intervals(std::vector<HalfInterval> intervals) {
    if (intervals.empty()) {
        return intervals;
    }
    std::sort(intervals.begin(), intervals.end(),
              [](const HalfInterval& a, const HalfInterval& b) { return a.lo < b.lo; });
    std::vector<HalfInterval> merged;
    merged.push_back(intervals.front());
    for (std::size_t i = 1; i < intervals.size(); ++i) {
        HalfInterval& tail = merged.back();
        if (intervals[i].lo <= tail.hi) {
            tail.hi = std::max(tail.hi, intervals[i].hi);
        } else {
            merged.push_back(intervals[i]);
        }
    }
    return merged;
}

struct PlacementOutput {
    std::vector<std::uint64_t> group_offset;
    std::uint64_t peak = 0;
};

// Deterministic interval allocator. At each step only blocks that actually
// conflict (pinned storage or simultaneously-live groups) are occupied; freed
// regions remain reusable by later, non-overlapping tensors.
PlacementOutput place_groups(const std::vector<Group>& groups,
                             const std::vector<std::size_t>& order) {
    PlacementOutput output;
    output.group_offset.assign(groups.size(), 0);
    std::vector<PlacedBlock> blocks;

    for (const std::size_t group_index : order) {
        const Group& group = groups[group_index];

        std::vector<HalfInterval> occupied;
        for (const PlacedBlock& block : blocks) {
            if (block_conflicts(block, group)) {
                occupied.push_back(block.interval);
            }
        }
        occupied = merge_intervals(occupied);

        std::vector<HalfInterval> gaps;
        std::uint64_t cursor = 0;
        for (const HalfInterval& interval : occupied) {
            if (interval.lo > cursor) {
                gaps.push_back(HalfInterval{cursor, interval.lo});
            }
            cursor = std::max(cursor, interval.hi);
        }
        gaps.push_back(HalfInterval{cursor, kInfinity});

        std::uint64_t chosen_start = kInfinity;
        std::uint64_t chosen_gap_length = kInfinity;
        for (const HalfInterval& gap : gaps) {
            const std::uint64_t start =
                next_phase(gap.lo, group.constraint.mod, group.constraint.rem);
            const std::uint64_t end = start + group.size;
            if (start < gap.lo || end <= start) {
                continue;  // Overflow or phase beyond this gap's reach.
            }
            const bool fits_finite = gap.hi != kInfinity && end <= gap.hi;
            if (!fits_finite && gap.hi != kInfinity) {
                continue;
            }
            const std::uint64_t gap_length =
                gap.hi == kInfinity ? kInfinity : gap.hi - gap.lo;
            if (gap_length < chosen_gap_length ||
                (gap_length == chosen_gap_length && start < chosen_start)) {
                chosen_gap_length = gap_length;
                chosen_start = start;
            }
        }

        if (chosen_start == kInfinity) {
            // No finite gap fits: extend the workspace at its current high end.
            chosen_start = next_phase(cursor, group.constraint.mod, group.constraint.rem);
        }

        output.group_offset[group_index] = chosen_start;
        output.peak = std::max(output.peak, chosen_start + group.size);
        blocks.push_back(PlacedBlock{
            HalfInterval{chosen_start, chosen_start + group.size},
            group.birth, group.death, group.pinned});
    }
    return output;
}

// Strategy 1: size descending, tie broken by deterministic group order, then
// best-fit gap (smallest hole that satisfies every alignment constraint).
PlacementOutput place_size_best_fit(const std::vector<Group>& groups) {
    std::vector<std::size_t> order(groups.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        if (groups[a].size != groups[b].size) {
            return groups[a].size > groups[b].size;
        }
        return groups[a].order < groups[b].order;
    });
    return place_groups(groups, order);
}

// Strategy 2: breadth/congestion first. The score of a group is the total size
// of groups whose lifetimes overlap it (its local crowdedness). Crowded windows
// are placed first; best-fit gap selection still applies to each placement.
PlacementOutput place_greedy_breadth(const std::vector<Group>& groups) {
    const std::size_t count = groups.size();
    std::vector<std::uint64_t> congestion(count, 0);
    for (std::size_t i = 0; i < count; ++i) {
        for (std::size_t j = 0; j < count; ++j) {
            if (lifetimes_overlap(groups[i].birth, groups[i].death,
                                  groups[j].birth, groups[j].death)) {
                congestion[i] += groups[j].size;
            }
        }
    }
    std::vector<std::size_t> order(count);
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        if (congestion[a] != congestion[b]) {
            return congestion[a] > congestion[b];
        }
        if (groups[a].size != groups[b].size) {
            return groups[a].size > groups[b].size;
        }
        return groups[a].order < groups[b].order;
    });
    return place_groups(groups, order);
}

// Naive bump allocation: every group gets a fresh aligned chunk, no reuse.
std::uint64_t place_naive_peak(const std::vector<Group>& groups) {
    std::uint64_t peak = 0;
    for (const Group& group : groups) {
        const std::uint64_t start =
            next_phase(peak, group.constraint.mod, group.constraint.rem);
        peak = start + group.size;
    }
    return peak;
}

// Lower bound: maximum total bytes of simultaneously live ownership groups.
std::uint64_t peak_live_groups(const std::vector<Group>& groups) {
    std::uint64_t peak = 0;
    for (const Group& probe : groups) {
        std::uint64_t live = 0;
        for (const Group& other : groups) {
            if (lifetimes_overlap(probe.birth, probe.death, other.birth, other.death)) {
                live += other.size;
            }
        }
        peak = std::max(peak, live);
    }
    return peak;
}

}  // namespace

std::uint64_t peak_live_bytes_raw(const std::vector<TensorSpec>& tensors) {
    std::uint64_t peak = 0;
    for (const TensorSpec& probe : tensors) {
        std::uint64_t live = 0;
        for (const TensorSpec& other : tensors) {
            if (probe.birth_op <= other.death_op && other.birth_op <= probe.death_op) {
                live += other.size_bytes;
            }
        }
        peak = std::max(peak, live);
    }
    return peak;
}

PlanResult plan(const std::vector<TensorSpec>& tensors) {
    PlanResult result;

    const std::string structural_error = validate_structure(tensors);
    if (!structural_error.empty()) {
        result.ok = false;
        result.error = structural_error;
        return result;
    }

    Context ctx;
    ctx.tensors = tensors;
    for (std::size_t i = 0; i < tensors.size(); ++i) {
        ctx.index_of.emplace(tensors[i].id, i);
    }
    const std::string view_error = build_view_metadata(&ctx);
    if (!view_error.empty()) {
        result.ok = false;
        result.error = view_error;
        return result;
    }

    const std::vector<InPlaceDecision> decisions = decide_in_place(ctx);
    for (const InPlaceDecision& decision : decisions) {
        if (!decision.accepted) {
            result.in_place_rejections.push_back(
                "rejected in-place '" + ctx.tensors[decision.output].id + "' -> '" +
                ctx.tensors[decision.source].id + "': " + decision.reason);
        }
    }

    BuiltGroups built = build_groups(ctx, decisions);
    if (!built.error.empty()) {
        result.ok = false;
        result.error = built.error;
        return result;
    }

    const PlacementOutput size_fit = place_size_best_fit(built.groups);
    const PlacementOutput breadth = place_greedy_breadth(built.groups);

    const bool size_is_best = size_fit.peak <= breadth.peak;
    const PlacementOutput& chosen = size_is_best ? size_fit : breadth;
    result.size_best_fit_peak = size_fit.peak;
    result.breadth_peak = breadth.peak;
    result.selected_strategy =
        size_is_best ? std::string("size_best_fit") : std::string("greedy_breadth");

    result.naive_no_reuse_peak = place_naive_peak(built.groups);
    result.peak_live_lower_bound = peak_live_groups(built.groups);
    result.workspace_size = chosen.peak;

    std::unordered_map<std::size_t, bool> accepted_by_output;
    for (const InPlaceDecision& decision : decisions) {
        accepted_by_output[decision.output] = decision.accepted;
    }

    result.assignments.reserve(tensors.size());
    for (std::size_t i = 0; i < tensors.size(); ++i) {
        const std::size_t group_index = built.tensor_group[i];
        const std::uint64_t base = chosen.group_offset[group_index];
        TensorAssignment assignment;
        assignment.id = tensors[i].id;
        assignment.offset = base + ctx.abs_view_offset[i];
        assignment.size_bytes = tensors[i].size_bytes;
        assignment.alignment = tensors[i].alignment;
        assignment.effective_birth_op = tensors[i].birth_op;
        assignment.effective_death_op = ctx.effective_death[i];
        assignment.is_view = tensors[i].has_view;
        assignment.view_root_id = tensors[ctx.view_root[i]].id;
        const auto accepted = accepted_by_output.find(i);
        assignment.in_place_accepted = accepted != accepted_by_output.end() && accepted->second;
        result.assignments.push_back(assignment);
    }

    if (result.peak_live_lower_bound > 0) {
        result.fragmentation_ratio_x1e4 =
            (result.workspace_size * 10000ULL) / result.peak_live_lower_bound;
    }

    const VerifyReport report =
        verify_plan(tensors, result.assignments, result.workspace_size);
    if (!report.ok) {
        result.ok = false;
        std::ostringstream stream;
        stream << "internal verification failed:";
        for (const std::string& violation : report.violations) {
            stream << " [" << violation << "]";
        }
        result.error = stream.str();
        return result;
    }

    result.ok = true;
    return result;
}

VerifyReport verify_plan(const std::vector<TensorSpec>& tensors,
                         const std::vector<TensorAssignment>& assignments,
                         std::uint64_t workspace_size) {
    VerifyReport report;
    const auto fail = [&](std::string message) {
        report.ok = false;
        report.violations.push_back(std::move(message));
    };

    if (tensors.size() != assignments.size()) {
        fail("assignment count does not match tensor count");
        return report;
    }

    const std::string structural_error = validate_structure(tensors);
    if (!structural_error.empty()) {
        fail(structural_error);
        return report;
    }

    std::unordered_map<std::string, std::size_t> index_of;
    index_of.reserve(tensors.size());
    for (std::size_t i = 0; i < tensors.size(); ++i) {
        index_of.emplace(tensors[i].id, i);
    }

    Context ctx;
    ctx.tensors = tensors;
    ctx.index_of = index_of;
    const std::string view_error = build_view_metadata(&ctx);
    if (!view_error.empty()) {
        fail(view_error);
        return report;
    }

    std::vector<std::size_t> assignment_index(tensors.size(), 0);
    for (std::size_t i = 0; i < assignments.size(); ++i) {
        const auto found = index_of.find(assignments[i].id);
        if (found == index_of.end()) {
            fail("assignment for unknown tensor '" + assignments[i].id + "'");
            return report;
        }
        assignment_index[found->second] = i;
    }

    std::uint64_t derived_workspace = 0;
    for (const TensorAssignment& assignment : assignments) {
        derived_workspace =
            std::max(derived_workspace, assignment.offset + assignment.size_bytes);
    }
    if (workspace_size == 0) {
        workspace_size = derived_workspace;
    } else if (derived_workspace > workspace_size) {
        fail("assignments exceed the declared workspace size");
    }

    // Re-derive legal aliasing exactly as the planner must.
    const std::vector<InPlaceDecision> decisions = decide_in_place(ctx);
    Dsu dsu(tensors.size());
    for (std::size_t i = 0; i < tensors.size(); ++i) {
        if (ctx.view_parent[i] >= 0) {
            dsu.unite(ctx.view_root[i], i);
        }
    }
 for (const InPlaceDecision& decision : decisions) {
        if (decision.accepted) {
            dsu.unite(decision.source, decision.output);
        }
    }

    // Per-tensor checks: workspace bounds, alignment and view relative offsets.
    for (std::size_t i = 0; i < tensors.size(); ++i) {
        const TensorSpec& tensor = tensors[i];
        const TensorAssignment& assignment = assignments[assignment_index[i]];
        const std::uint64_t end = assignment.offset + assignment.size_bytes;
        if (end > workspace_size || end < assignment.offset) {
            fail("tensor '" + tensor.id + "' interval exceeds the workspace");
        }
        if (assignment.offset % tensor.alignment != 0) {
            fail("tensor '" + tensor.id + "' offset violates alignment " +
                 std::to_string(tensor.alignment));
        }
        if (tensor.has_view) {
            const std::size_t parent = index_of.at(tensor.view.parent_id);
            const std::uint64_t expected =
                assignments[assignment_index[parent]].offset +
                tensor.view.rel_offset;
            if (assignment.offset != expected) {
                fail("view '" + tensor.id + "' offset does not match parent relative offset");
            }
        }
    }

    // O(N^2) pairwise interval/lifetime conflict verification.
    for (std::size_t i = 0; i < tensors.size(); ++i) {
        for (std::size_t j = i + 1; j < tensors.size(); ++j) {
            if (!lifetimes_overlap(tensors[i].birth_op, ctx.effective_death[i],
                                   tensors[j].birth_op, ctx.effective_death[j])) {
                continue;
            }
            const TensorAssignment& left = assignments[assignment_index[i]];
            const TensorAssignment& right = assignments[assignment_index[j]];
            const HalfInterval left_interval{left.offset, left.offset + left.size_bytes};
            const HalfInterval right_interval{right.offset, right.offset + right.size_bytes};
            if (!intervals_intersect(left_interval, right_interval)) {
                continue;
            }
            if (dsu.find(i) == dsu.find(j)) {
                continue;  // Legal alias: same view family or accepted in-place pair.
            }
            if (tensors[i].pinned || tensors[j].pinned) {
                fail("pinned tensor storage overlaps '" + tensors[i].id + "' and '" +
                     tensors[j].id + "'");
            } else {
                fail("simultaneously live tensors '" + tensors[i].id + "' and '" +
                     tensors[j].id + "' have overlapping byte intervals");
            }
        }
    }

    // Every accepted in-place pair must literally share one offset.
    for (const InPlaceDecision& decision : decisions) {
        if (!decision.accepted) {
            continue;
        }
        const std::uint64_t source_offset =
            assignments[assignment_index[decision.source]].offset;
        const std::uint64_t output_offset =
            assignments[assignment_index[decision.output]].offset;
        if (source_offset != output_offset) {
            fail("accepted in-place pair '" +
                 ctx.tensors[decision.output].id + "' / '" +
                 ctx.tensors[decision.source].id + "' does not share an offset");
        }
    }
    return report;
}

}  // namespace memplan
