#ifndef CGMEM_CGROUP_MEM_HPP
#define CGMEM_CGROUP_MEM_HPP

// cgroup_mem.hpp - hierarchical cgroup v2 memory protection and reclaim.
//
// A header-only, dependency-free (standard library only) C++17 model of the
// Linux cgroup v2 memory controller semantics for memory.min / memory.low /
// memory.high / memory.max, including:
//
//   * arbitrary-depth cgroup trees with u64 page accounting;
//   * top-down effective protection (emin / elow) mirroring
//     page_counter_calculate_protection();
//   * overcommit scaling by actual protected usage min(usage, setting);
//   * work-conserving redistribution of unclaimed protection to siblings;
//   * memory_recursiveprot "floating" protection propagation;
//   * two-phase reclaim (elow first, then emin) with exact page allocation;
//   * OOM candidate selection for leaves and oom.group=1 units;
//   * memory.high throttling ratios and memory.max breach detection;
//   * incremental (dirty-tracked) recomputation after hot updates / moves.
//
// All intermediate products use 128-bit arithmetic where the compiler exposes
// it (__SIZEOF_INT128__), with a portable 64-bit fallback.
//
// The library is single-threaded.  Callers must provide external
// synchronization when sharing one MemoryTree between threads.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace cgmem {

// ---------------------------------------------------------------------------
// Basic value types
// ---------------------------------------------------------------------------

using Pages = std::uint64_t;
using Id = std::uint64_t;
using Generation = std::uint64_t;

// "memory.max"/"memory.high" use a sentinel for "no limit".
inline constexpr Pages kUnlimited = std::numeric_limits<Pages>::max();
inline constexpr Id kNoId = 0;

struct Config {
    Pages min = 0;            // memory.min   (hard protection)
    Pages low = 0;            // memory.low   (best-effort protection)
    Pages high = kUnlimited;  // memory.high  (throttling threshold)
    Pages max = kUnlimited;   // memory.max   (hard limit)
};

struct Protection {
    Pages emin = 0;
    Pages elow = 0;
};

// Per-subtree override of the mount-level memory_recursiveprot flag.
// Inherit resolves to the closest explicit ancestor, then to the mount flag.
enum class RecursiveProt : std::uint8_t {
    Inherit = 0,
    Off = 1,
    On = 2,
};

struct NodeInfo {
    Id id = kNoId;
    Id parent = kNoId;
    Pages current = 0;       // hierarchical usage ("memory.current")
    Pages self_current = 0;  // pages charged directly to this cgroup
    Config config{};
    Protection protection{};
    std::uint32_t depth = 0;
    bool oom_group = false;
    std::int32_t oom_score_adj = 0;
    bool recursive_prot_effective = false;
    std::size_t child_count = 0;
};

struct Stats {
    std::uint64_t full_recomputes = 0;
    std::uint64_t incremental_recomputes = 0;
    std::uint64_t nodes_recomputed = 0;
    std::uint64_t reclaim_plans = 0;
};

enum class ReclaimPhase : std::uint8_t {
    Low = 1,  // protect memory.low (elow); unreclaimable below elow
    Min = 2,  // protect memory.min (emin); hard floor
};

struct ReclaimAllocation {
    Id node = kNoId;  // cgroup whose directly charged pages are reclaimed
    Pages self_pages = 0;
    ReclaimPhase phase = ReclaimPhase::Low;
};

// A killable unit: either a leaf/self-charged cgroup or an oom.group=1
// cgroup whose whole subtree is killed as one unit.
struct OomCandidate {
    Id unit = kNoId;
    bool group = false;
    Pages killable = 0;        // pages released by killing the unit
    std::int32_t oom_score_adj = 0;
};

struct ReclaimPlan {
    Id root = kNoId;
    Pages target = 0;
    Pages phase1_reclaimed = 0;  // pages taken from above elow
    Pages phase2_reclaimed = 0;  // pages taken down to emin
    Pages reclaimed_total = 0;
    Pages unmet = 0;             // target - reclaimed_total
    bool oom_required = false;   // unmet > 0: only emin-protected pages remain
    bool oom_satisfiable = false;
    Id oom_victim = kNoId;
    std::vector<ReclaimAllocation> allocations;
    std::vector<OomCandidate> oom_candidates;  // best first
    Generation tree_generation = 0;

    [[nodiscard]] Pages reclaimed_by(Id id) const noexcept
    {
        Pages total = 0;
        for (const ReclaimAllocation& a : allocations) {
            if (a.node == id) {
                total = detail_saturating_add(total, a.self_pages);
            }
        }
        return total;
    }

private:
    static Pages detail_saturating_add(Pages a, Pages b) noexcept
    {
        return (a > kUnlimited - b) ? kUnlimited : static_cast<Pages>(a + b);
    }
};

struct ThrottleInfo {
    Pages usage = 0;
    Pages high = kUnlimited;
    Pages over_high = 0;
    // floor(over_high * 1e6 / high), clamped to [0, 1e6].  A zero high
    // limit maps any usage above it to 1e6 (100% over the threshold).
    std::uint32_t throttle_ppm = 0;
    bool high_exceeded = false;
    Pages max = kUnlimited;
    Pages over_max = 0;
    bool max_exceeded = false;
};

// ---------------------------------------------------------------------------
// 128-bit helpers
// ---------------------------------------------------------------------------

namespace detail {

inline Pages sat_add(Pages a, Pages b) noexcept
{
    return (a > kUnlimited - b) ? kUnlimited : static_cast<Pages>(a + b);
}

#if defined(__SIZEOF_INT128__) && !defined(CGMEM_NO_INT128)

__extension__ typedef unsigned __int128 Wide;

inline Pages mul_div(Pages a, Pages b, Pages d) noexcept
{
    if (d == 0) {
        return 0;
    }
    const Wide product = static_cast<Wide>(a) * static_cast<Wide>(b);
    const Wide quotient = product / static_cast<Wide>(d);
    if (quotient > static_cast<Wide>(kUnlimited)) {
        return kUnlimited;
    }
    return static_cast<Pages>(quotient);
}

inline Pages mul_div_rem(Pages a, Pages b, Pages d, Pages& rem) noexcept
{
    rem = 0;
    if (d == 0) {
        return 0;
    }
    const Wide product = static_cast<Wide>(a) * static_cast<Wide>(b);
    rem = static_cast<Pages>(product % static_cast<Wide>(d));
    const Wide quotient = product / static_cast<Wide>(d);
    if (quotient > static_cast<Wide>(kUnlimited)) {
        return kUnlimited;
    }
    return static_cast<Pages>(quotient);
}

inline Wide to_wide(Pages value) noexcept
{
    return static_cast<Wide>(value);
}

inline bool wide_greater(Wide a, Wide b) noexcept
{
    return a > b;
}

inline bool wide_equal(Wide a, Wide b) noexcept
{
    return a == b;
}

#else  // portable fallback: 64x64 -> 128 via 32-bit limbs

struct Wide {
    Pages hi = 0;
    Pages lo = 0;
};

inline Wide mul_wide(Pages a, Pages b) noexcept
{
    const Pages a0 = a & 0xffffffffULL;
    const Pages a1 = a >> 32;
    const Pages b0 = b & 0xffffffffULL;
    const Pages b1 = b >> 32;
    const Pages p00 = a0 * b0;
    const Pages p01 = a0 * b1;
    const Pages p10 = a1 * b0;
    const Pages p11 = a1 * b1;
    const Pages mid = (p00 >> 32) + (p01 & 0xffffffffULL) +
                      (p10 & 0xffffffffULL);
    Wide r;
    r.lo = (p00 & 0xffffffffULL) | (mid << 32);
    r.hi = p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
    return r;
}

// Divide (hi,lo) by d.  Returns the low 64 bits of the quotient and saturates
// to kUnlimited if the quotient does not fit.
inline Pages div_wide(Pages hi, Pages lo, Pages d, Pages& rem) noexcept
{
    Pages quotient = 0;
    Pages remainder = 0;
    for (int bit = 127; bit >= 0; --bit) {
        const Pages source = (bit >= 64) ? hi : lo;
        const unsigned shift = static_cast<unsigned>(bit >= 64 ? bit - 64 : bit);
        const bool one = ((source >> shift) & 1ULL) != 0;
        const bool carry = (remainder >> 63) != 0;
        remainder = (remainder << 1) | (one ? 1ULL : 0ULL);
        if (carry || remainder >= d) {
            remainder -= d;
            if (bit >= 64) {
                rem = remainder;
                return kUnlimited;
            }
            quotient |= (1ULL << static_cast<unsigned>(bit));
        }
    }
    rem = remainder;
    return quotient;
}

inline Pages mul_div_rem(Pages a, Pages b, Pages d, Pages& rem) noexcept
{
    rem = 0;
    if (d == 0) {
        return 0;
    }
    const Wide product = mul_wide(a, b);
    return div_wide(product.hi, product.lo, d, rem);
}

inline Pages mul_div(Pages a, Pages b, Pages d) noexcept
{
    Pages rem = 0;
    return mul_div_rem(a, b, d, rem);
}

inline Wide to_wide(Pages value) noexcept
{
    return Wide{0, value};
}

inline bool wide_greater(Wide a, Wide b) noexcept
{
    if (a.hi != b.hi) {
        return a.hi > b.hi;
    }
    return a.lo > b.lo;
}

inline bool wide_equal(Wide a, Wide b) noexcept
{
    return a.hi == b.hi && a.lo == b.lo;
}

#endif

// Split "total" proportionally over "caps" using the largest-remainder
// method.  Guarantees: sum(shares) == min(total, sum(caps)) and
// shares[i] <= caps[i].  Deterministic: ties break on the lower index.
inline void split_exact(Pages total, const std::vector<Pages>& caps,
                        std::vector<Pages>& shares)
{
    shares.assign(caps.size(), 0);
    if (total == 0 || caps.empty()) {
        return;
    }

#if defined(__SIZEOF_INT128__) && !defined(CGMEM_NO_INT128)
    Wide weight_sum = 0;
    for (const Pages cap : caps) {
        weight_sum += static_cast<Wide>(cap);
    }
    if (wide_equal(weight_sum, 0)) {
        return;
    }
    if (static_cast<Wide>(total) >= weight_sum) {
        shares = caps;
        return;
    }

    struct Remainder {
        Wide value;
        std::size_t index;
    };
    std::vector<Remainder> remainders;
    remainders.reserve(caps.size());

    Pages assigned = 0;
    for (std::size_t i = 0; i < caps.size(); ++i) {
        const Wide product = static_cast<Wide>(total) *
                             static_cast<Wide>(caps[i]);
        const Wide base = product / weight_sum;
        const Wide rem = product % weight_sum;
        shares[i] = static_cast<Pages>(base);
        assigned = sat_add(assigned, shares[i]);
        if (wide_greater(rem, 0)) {
            remainders.push_back(Remainder{rem, i});
        }
    }

    Pages leftover = total - assigned;
    std::stable_sort(remainders.begin(), remainders.end(),
                     [](const Remainder& a, const Remainder& b) {
                         if (!wide_equal(a.value, b.value)) {
                             return wide_greater(a.value, b.value);
                         }
                         return a.index < b.index;
                     });
    for (std::size_t i = 0; i < remainders.size() && leftover > 0; ++i) {
        shares[remainders[i].index] += 1;
        --leftover;
    }
#else
    Pages weight_sum = 0;
    bool overflow = false;
    for (const Pages cap : caps) {
        if (weight_sum > kUnlimited - cap) {
            overflow = true;
            weight_sum = kUnlimited;
            break;
        }
        weight_sum += cap;
    }
    if (weight_sum == 0) {
        return;
    }
    if (total >= weight_sum) {
        shares = caps;
        return;
    }
    if (overflow) {
        // Pathological tree whose capacities do not fit in 64 bits:
        // sequential water-filling keeps the total exact.
        Pages remaining = total;
        Pages weight_left = weight_sum;
        for (std::size_t i = 0; i < caps.size() && remaining > 0; ++i) {
            if (caps[i] == 0 || weight_left == 0) {
                continue;
            }
            Pages share = mul_div(remaining, caps[i], weight_left);
            if (share > caps[i]) {
                share = caps[i];
            }
            shares[i] = share;
            remaining -= share;
            weight_left = (weight_left >= caps[i]) ? weight_left - caps[i] : 0;
        }
        if (remaining > 0) {
            for (std::size_t i = 0; i < caps.size() && remaining > 0; ++i) {
                const Pages room = caps[i] - shares[i];
                const Pages add = std::min(room, remaining);
                shares[i] += add;
                remaining -= add;
            }
        }
        return;
    }

    struct Remainder {
        Pages value;
        std::size_t index;
    };
    std::vector<Remainder> remainders;
    remainders.reserve(caps.size());
    Pages assigned = 0;
    for (std::size_t i = 0; i < caps.size(); ++i) {
        Pages rem = 0;
        Pages base = mul_div_rem(total, caps[i], weight_sum, rem);
        if (base > caps[i]) {
            base = caps[i];
        }
        shares[i] = base;
        assigned = sat_add(assigned, base);
        if (rem > 0) {
            remainders.push_back(Remainder{rem, i});
        }
    }
    Pages leftover = total - assigned;
    std::stable_sort(remainders.begin(), remainders.end(),
                     [](const Remainder& a, const Remainder& b) {
                         if (a.value != b.value) {
                             return a.value > b.value;
                         }
                         return a.index < b.index;
                     });
    for (std::size_t i = 0; i < remainders.size() && leftover > 0; ++i) {
        shares[remainders[i].index] += 1;
        --leftover;
    }
#endif
}

}  // namespace detail

// ---------------------------------------------------------------------------
// MemoryTree
// ---------------------------------------------------------------------------

class MemoryTree {
public:
    explicit MemoryTree(bool mount_recursive_prot = false)
        : mount_recursive_prot_(mount_recursive_prot)
    {
    }

    MemoryTree(const MemoryTree&) = delete;
    MemoryTree& operator=(const MemoryTree&) = delete;

    // ---- construction ----------------------------------------------------

    Id create_root()
    {
        if (root_ != kNoId) {
            return kNoId;
        }
        const Id id = allocate_node();
        if (id == kNoId) {
            return kNoId;
        }
        Node* n = get(id);
        n->parent = kNoId;
        n->depth = 0;
        n->prot = Protection{0, 0};
        n->rec_effective = mount_recursive_prot_;
        root_ = id;
        mark_dirty_node(id, false);
        ++generation_;
        return id;
    }

    Id add_child(Id parent, Config cfg = Config{}, Pages current = 0)
    {
        Node* p = get(parent);
        if (p == nullptr) {
            return kNoId;
        }
        const Id id = allocate_node();
        if (id == kNoId) {
            return kNoId;
        }
        Node* n = get(id);
        n->parent = parent;
        n->depth = p->depth + 1;
        n->cfg = cfg;
        n->self = current;
        n->subtree = current;
        n->rec = RecursiveProt::Inherit;
        n->rec_effective = p->rec_effective;
        p->children.push_back(id);
        add_usage_to_ancestors(n, current);
        if (current == 0) {
            mark_dirty_node(id, false);
        } else {
            mark_usage_change(id);
        }
        ++generation_;
        return id;
    }

    // Removes id and its entire subtree.  Removing the root clears the tree.
    bool remove_subtree(Id id)
    {
        Node* n = get(id);
        if (n == nullptr) {
            return false;
        }
        if (id == root_) {
            clear();
            return true;
        }
        const Id parent_id = n->parent;
        Node* p = get(parent_id);
        if (p == nullptr) {
            return false;
        }
        const Pages removed = n->subtree;
        subtract_usage_from_ancestors(n, removed);
        erase_child(p, id);

        std::vector<Id> stack;
        stack.push_back(id);
        while (!stack.empty()) {
            const Id cur = stack.back();
            stack.pop_back();
            Node* node = get(cur);
            if (node == nullptr) {
                continue;
            }
            for (const Id child : node->children) {
                stack.push_back(child);
            }
            destroy_slot(cur);
        }
        mark_usage_change(parent_id);
        ++generation_;
        return true;
    }

    // Reparents a subtree.  Rejects cycles and the root.
    bool move_subtree(Id id, Id new_parent)
    {
        Node* n = get(id);
        Node* np = get(new_parent);
        if (n == nullptr || np == nullptr || id == root_) {
            return false;
        }
        if (n->parent == new_parent) {
            return true;
        }
        for (Id a = new_parent; a != kNoId; a = parent_of(a)) {
            if (a == id) {
                return false;
            }
        }
        Node* op = get(n->parent);
        if (op == nullptr) {
            return false;
        }
        const Id old_parent = n->parent;
        const Pages moved = n->subtree;
        subtract_usage_from_ancestors(n, moved);
        erase_child(op, id);
        np->children.push_back(id);
        n->parent = new_parent;
        refresh_depth(n);
        add_usage_to_ancestors(n, moved);

        mark_usage_change(old_parent);
        mark_usage_change(new_parent);
        mark_dirty_node(id, false);
        ++generation_;
        return true;
    }

    void clear()
    {
        slots_.clear();
        free_slots_.clear();
        dirty_.clear();
        root_ = kNoId;
        alive_ = 0;
        ++generation_;
    }

    // ---- usage updates ---------------------------------------------------

    bool set_current(Id id, Pages pages)
    {
        Node* n = get(id);
        if (n == nullptr) {
            return false;
        }
        const Pages old = n->self;
        n->self = pages;
        if (pages >= old) {
            add_usage_to_self_and_ancestors(n, pages - old);
        } else {
            subtract_usage_from_self_and_ancestors(n, old - pages);
        }
        mark_usage_change(id);
        ++generation_;
        return true;
    }

    bool charge(Id id, Pages pages)
    {
        Node* n = get(id);
        if (n == nullptr || pages > kUnlimited - n->self) {
            return false;
        }
        return set_current(id, n->self + pages);
    }

    bool uncharge(Id id, Pages pages)
    {
        Node* n = get(id);
        if (n == nullptr || pages > n->self) {
            return false;
        }
        return set_current(id, n->self - pages);
    }

    // ---- configuration ---------------------------------------------------

    bool set_config(Id id, Config cfg)
    {
        Node* n = get(id);
        if (n == nullptr) {
            return false;
        }
        n->cfg = cfg;
        mark_setting_change(id);
        ++generation_;
        return true;
    }

    bool set_min(Id id, Pages pages)
    {
        Config cfg = config(id);
        cfg.min = pages;
        return set_config(id, cfg);
    }

    bool set_low(Id id, Pages pages)
    {
        Config cfg = config(id);
        cfg.low = pages;
        return set_config(id, cfg);
    }

    bool set_high(Id id, Pages pages)
    {
        Config cfg = config(id);
        cfg.high = pages;
        return set_config(id, cfg);
    }

    bool set_max(Id id, Pages pages)
    {
        Config cfg = config(id);
        cfg.max = pages;
        return set_config(id, cfg);
    }

    bool set_oom_group(Id id, bool enabled)
    {
        Node* n = get(id);
        if (n == nullptr) {
            return false;
        }
        n->oom_group = enabled;
        ++generation_;
        return true;
    }

    bool set_oom_score_adj(Id id, std::int32_t score)
    {
        Node* n = get(id);
        if (n == nullptr) {
            return false;
        }
        if (score < -1000) {
            score = -1000;
        } else if (score > 1000) {
            score = 1000;
        }
        n->oom_score_adj = score;
        ++generation_;
        return true;
    }

    void set_mount_recursive_prot(bool enabled)
    {
        mount_recursive_prot_ = enabled;
        if (root_ != kNoId) {
            mark_dirty_node(root_, false);
        }
        ++generation_;
    }

    bool set_recursive_prot(Id id, bool enabled)
    {
        Node* n = get(id);
        if (n == nullptr) {
            return false;
        }
        n->rec = enabled ? RecursiveProt::On : RecursiveProt::Off;
        mark_dirty_node(id, false);
        ++generation_;
        return true;
    }

    bool clear_recursive_prot(Id id)
    {
        Node* n = get(id);
        if (n == nullptr) {
            return false;
        }
        n->rec = RecursiveProt::Inherit;
        mark_dirty_node(id, false);
        ++generation_;
        return true;
    }

    // ---- queries ---------------------------------------------------------

    [[nodiscard]] bool empty() const noexcept { return root_ == kNoId; }
    [[nodiscard]] Id root() const noexcept { return root_; }
    [[nodiscard]] std::size_t size() const noexcept { return alive_; }
    [[nodiscard]] Generation generation() const noexcept
    {
        return generation_;
    }
    [[nodiscard]] bool mount_recursive_prot() const noexcept
    {
        return mount_recursive_prot_;
    }
    [[nodiscard]] const Stats& stats() const noexcept { return stats_; }
    void reset_stats() noexcept { stats_ = Stats{}; }

    [[nodiscard]] Id parent(Id id) const noexcept { return parent_of(id); }

    [[nodiscard]] std::size_t child_count(Id id) const noexcept
    {
        const Node* n = get(id);
        return n == nullptr ? 0 : n->children.size();
    }

    [[nodiscard]] Id child(Id id, std::size_t index) const noexcept
    {
        const Node* n = get(id);
        if (n == nullptr || index >= n->children.size()) {
            return kNoId;
        }
        return n->children[index];
    }

    [[nodiscard]] Pages current(Id id) const noexcept
    {
        const Node* n = get(id);
        return n == nullptr ? 0 : n->subtree;
    }

    [[nodiscard]] Pages self_current(Id id) const noexcept
    {
        const Node* n = get(id);
        return n == nullptr ? 0 : n->self;
    }

    [[nodiscard]] Config config(Id id) const noexcept
    {
        const Node* n = get(id);
        return n == nullptr ? Config{} : n->cfg;
    }

    [[nodiscard]] Protection protection(Id id) const noexcept
    {
        const Node* n = get(id);
        return n == nullptr ? Protection{} : n->prot;
    }

    [[nodiscard]] std::uint32_t depth(Id id) const noexcept
    {
        const Node* n = get(id);
        return n == nullptr ? 0 : n->depth;
    }

    [[nodiscard]] bool oom_group(Id id) const noexcept
    {
        const Node* n = get(id);
        return n != nullptr && n->oom_group;
    }

    [[nodiscard]] std::int32_t oom_score_adj(Id id) const noexcept
    {
        const Node* n = get(id);
        return n == nullptr ? 0 : n->oom_score_adj;
    }

    [[nodiscard]] bool is_protection_stale(Id id) const noexcept
    {
        const Node* n = get(id);
        return n == nullptr || n->prot_dirty;
    }

    [[nodiscard]] bool recursive_prot_effective(Id id) const noexcept
    {
        const Node* n = get(id);
        return n != nullptr && n->rec_effective;
    }

    [[nodiscard]] NodeInfo info(Id id) const noexcept
    {
        NodeInfo out;
        const Node* n = get(id);
        if (n == nullptr) {
            return out;
        }
        out.id = n->id;
        out.parent = n->parent;
        out.current = n->subtree;
        out.self_current = n->self;
        out.config = n->cfg;
        out.protection = n->prot;
        out.depth = n->depth;
        out.oom_group = n->oom_group;
        out.oom_score_adj = n->oom_score_adj;
        out.recursive_prot_effective = n->rec_effective;
        out.child_count = n->children.size();
        return out;
    }

    // Pre-order list of all live ids.
    [[nodiscard]] std::vector<Id> nodes() const
    {
        std::vector<Id> out;
        if (root_ == kNoId) {
            return out;
        }
        std::vector<Id> stack;
        stack.push_back(root_);
        while (!stack.empty()) {
            const Id id = stack.back();
            stack.pop_back();
            const Node* n = get(id);
            if (n == nullptr) {
                continue;
            }
            out.push_back(id);
            for (auto it = n->children.rbegin(); it != n->children.rend();
                 ++it) {
                stack.push_back(*it);
            }
        }
        return out;
    }

    // Pre-order list of the subtree rooted at id.
    [[nodiscard]] std::vector<Id> subtree_nodes(Id id) const
    {
        std::vector<Id> out;
        if (get(id) == nullptr) {
            return out;
        }
        std::vector<Id> stack;
        stack.push_back(id);
        while (!stack.empty()) {
            const Id cur = stack.back();
            stack.pop_back();
            const Node* n = get(cur);
            if (n == nullptr) {
                continue;
            }
            out.push_back(cur);
            for (auto it = n->children.rbegin(); it != n->children.rend();
                 ++it) {
                stack.push_back(*it);
            }
        }
        return out;
    }

    // ---- effective protection -------------------------------------------

    // Full top-down recomputation of emin/elow for the whole tree.
    std::size_t compute_effective_protection()
    {
        if (root_ == kNoId) {
            dirty_.clear();
            return 0;
        }
        std::vector<Id> stack;
        stack.push_back(root_);
        std::size_t visited = 0;
        while (!stack.empty()) {
            const Id id = stack.back();
            stack.pop_back();
            Node* n = get(id);
            if (n == nullptr) {
                continue;
            }
            compute_one(n);
            n->prot_dirty = false;
            n->usage_dirty = false;
            ++visited;
            for (auto it = n->children.rbegin(); it != n->children.rend();
                 ++it) {
                stack.push_back(*it);
            }
        }
        dirty_.clear();
        ++stats_.full_recomputes;
        stats_.nodes_recomputed += visited;
        last_recompute_nodes_ = visited;
        return visited;
    }

    // Recomputes only nodes marked stale.  Parent values are guaranteed to be
    // fresher than children because the dirty list is processed by depth.
    std::size_t recompute_dirty()
    {
        if (root_ == kNoId) {
            dirty_.clear();
            return 0;
        }
        const auto cmp = [this](Id a, Id b) {
            return get(a)->depth > get(b)->depth;  // min-heap
        };
        std::vector<Id> heap;
        heap.reserve(dirty_.size());
        for (const Id id : dirty_) {
            const Node* n = get(id);
            if (n != nullptr && n->prot_dirty) {
                heap.push_back(id);
            }
        }
        dirty_.clear();
        std::make_heap(heap.begin(), heap.end(), cmp);

        const auto enqueue = [&](Id id, bool usage_dirty) {
            Node* n = get(id);
            if (n == nullptr) {
                return;
            }
            n->usage_dirty = n->usage_dirty || usage_dirty;
            if (!n->prot_dirty) {
                n->prot_dirty = true;
                heap.push_back(id);
                std::push_heap(heap.begin(), heap.end(), cmp);
            }
        };

        std::size_t visited = 0;
        while (!heap.empty()) {
            std::pop_heap(heap.begin(), heap.end(), cmp);
            const Id id = heap.back();
            heap.pop_back();
            Node* n = get(id);
            if (n == nullptr || !n->prot_dirty) {
                continue;
            }
            const Protection old_prot = n->prot;
            const bool old_rec = n->rec_effective;
            compute_one(n);
            n->prot_dirty = false;
            ++visited;
            const bool prot_changed = old_prot.emin != n->prot.emin ||
                                      old_prot.elow != n->prot.elow;
            const bool rec_changed = old_rec != n->rec_effective;
            const bool cascade =
                n->usage_dirty || prot_changed || rec_changed;
            n->usage_dirty = false;
            if (cascade) {
                for (const Id c : n->children) {
                    enqueue(c, false);
                }
            }
        }
        ++stats_.incremental_recomputes;
        stats_.nodes_recomputed += visited;
        last_recompute_nodes_ = visited;
        return visited;
    }

    [[nodiscard]] std::size_t last_recompute_nodes() const noexcept
    {
        return last_recompute_nodes_;
    }

    [[nodiscard]] std::size_t dirty_count() const noexcept
    {
        return dirty_.size();
    }

    // ---- throttling ------------------------------------------------------

    [[nodiscard]] ThrottleInfo throttle(Id id) const noexcept
    {
        ThrottleInfo out;
        const Node* n = get(id);
        if (n == nullptr) {
            return out;
        }
        out.usage = n->subtree;
        out.high = n->cfg.high;
        out.max = n->cfg.max;
        if (out.high != kUnlimited && out.usage > out.high) {
            out.high_exceeded = true;
            out.over_high = out.usage - out.high;
            const Pages ppm =
                out.high == 0
                    ? 1000000ULL
                    : detail::mul_div(out.over_high, 1000000ULL, out.high);
            out.throttle_ppm = static_cast<std::uint32_t>(
                std::min<Pages>(ppm, 1000000ULL));
        }
        if (out.max != kUnlimited && out.usage > out.max) {
            out.max_exceeded = true;
            out.over_max = out.usage - out.max;
        }
        return out;
    }

    [[nodiscard]] Pages excess_over_max(Id id) const noexcept
    {
        const Node* n = get(id);
        if (n == nullptr || n->cfg.max == kUnlimited ||
            n->subtree <= n->cfg.max) {
            return 0;
        }
        return n->subtree - n->cfg.max;
    }

    // ---- reclaim ---------------------------------------------------------

    // Plans reclaim from the subtree rooted at "from" (which may be the tree
    // root).  Effective protections are global: even when reclaiming from a
    // subtree, ancestors' emin/elow still cap its protection.
    //
    // Phase 1 skips pages at or below elow and distributes the target
    // proportionally to each node's reclaimable capacity above elow.
    // Phase 2 drops to emin and repeats.  If the target is still unmet, all
    // remaining pages are hard-protected and OOM candidates are ranked.
    ReclaimPlan plan_reclaim(Id from, Pages target)
    {
        ReclaimPlan plan;
        plan.root = from;
        plan.target = target;
        plan.tree_generation = generation_;
        ++stats_.reclaim_plans;
        const Node* source = get(from);
        if (source == nullptr || target == 0) {
            plan.unmet = target;
            return plan;
        }
        recompute_dirty();

        const std::vector<std::size_t> order = postorder_indices(from);
        std::vector<Pages> self_work(slots_.size(), 0);
        std::vector<Pages> sub_work(slots_.size(), 0);
        std::vector<Pages> guard(slots_.size(), 0);
        std::vector<Pages> avail(slots_.size(), 0);
        for (const std::size_t idx : order) {
            const Node* n = slots_[idx].node.get();
            self_work[idx] = n->self;
        }
        rebuild_subtree_sums(order, self_work, sub_work);

        // Phase 1: protect elow.
        for (const std::size_t idx : order) {
            guard[idx] = slots_[idx].node->prot.elow;
        }
        compute_avail(order, self_work, sub_work, guard, avail);
        const std::size_t root_idx = index_of(from);
        Pages remaining = target;
        Pages quota = std::min(remaining, avail[root_idx]);
        if (quota > 0) {
            distribute(quota, from, avail, self_work, ReclaimPhase::Low, plan);
            plan.phase1_reclaimed = quota;
            remaining -= quota;
        }

        // Phase 2: drop to emin, using usage after phase 1.
        if (remaining > 0) {
            rebuild_subtree_sums(order, self_work, sub_work);
            for (const std::size_t idx : order) {
                guard[idx] = slots_[idx].node->prot.emin;
            }
            compute_avail(order, self_work, sub_work, guard, avail);
            quota = std::min(remaining, avail[root_idx]);
            if (quota > 0) {
                distribute(quota, from, avail, self_work,
                           ReclaimPhase::Min, plan);
                plan.phase2_reclaimed = quota;
                remaining -= quota;
            }
        }

        plan.reclaimed_total =
            detail::sat_add(plan.phase1_reclaimed, plan.phase2_reclaimed);
        plan.unmet = remaining;
        if (remaining > 0) {
            plan.oom_required = true;
            collect_oom_candidates(from, plan.oom_candidates);
            if (!plan.oom_candidates.empty()) {
                plan.oom_victim = plan.oom_candidates.front().unit;
                plan.oom_satisfiable =
                    plan.oom_candidates.front().killable >= remaining;
            }
        }
        return plan;
    }

    [[nodiscard]] ReclaimPlan plan_reclaim_to_max(Id from)
    {
        return plan_reclaim(from, excess_over_max(from));
    }

    // Applies a plan produced by plan_reclaim() if the tree has not changed
    // in the meantime.
    bool apply(const ReclaimPlan& plan)
    {
        if (plan.tree_generation != generation_) {
            return false;
        }
        if (plan.allocations.empty()) {
            return true;
        }
        std::vector<Pages> planned(slots_.size(), 0);
        for (const ReclaimAllocation& alloc : plan.allocations) {
            const Node* n = get(alloc.node);
            if (n == nullptr) {
                return false;
            }
            const std::size_t idx = index_of(alloc.node);
            if (planned[idx] > n->self ||
                alloc.self_pages > n->self - planned[idx]) {
                return false;
            }
            planned[idx] += alloc.self_pages;
        }
        std::vector<Id> touched;
        for (const ReclaimAllocation& alloc : plan.allocations) {
            Node* n = get(alloc.node);
            n->self -= alloc.self_pages;
            subtract_usage_from_self_and_ancestors(n, alloc.self_pages);
            touched.push_back(alloc.node);
        }
        for (const Id id : touched) {
            mark_usage_change(id);
        }
        ++generation_;
        return true;
    }

    // ---- validation ------------------------------------------------------

    bool validate(std::string* error = nullptr) const
    {
        if (root_ == kNoId) {
            if (alive_ != 0) {
                set_error(error, "empty tree with live nodes");
                return false;
            }
            return true;
        }
        if (get(root_) == nullptr) {
            set_error(error, "root id is dangling");
            return false;
        }
        std::vector<Pages> sums(slots_.size(), 0);
        std::vector<std::uint8_t> listed(slots_.size(), 0);
        std::size_t seen = 0;
        std::vector<Id> stack;
        stack.push_back(root_);
        // Reversed preorder == children before parents.
        std::vector<std::size_t> order;
        while (!stack.empty()) {
            const Id id = stack.back();
            stack.pop_back();
            const Node* n = get(id);
            if (n == nullptr) {
                set_error(error, "dangling child id in tree");
                return false;
            }
            ++seen;
            order.push_back(index_of(id));
            if (id != root_ && get(n->parent) == nullptr) {
                set_error(error, "node has dangling parent");
                return false;
            }
            if (id == root_) {
                if (n->depth != 0) {
                    set_error(error, "root depth is not zero");
                    return false;
                }
            } else {
                const Node* p = get(n->parent);
                if (n->depth != p->depth + 1) {
                    set_error(error, "depth mismatch");
                    return false;
                }
            }
            for (const Id c : n->children) {
                const Node* cn = get(c);
                if (cn == nullptr || cn->parent != id) {
                    set_error(error, "child link is inconsistent");
                    return false;
                }
                const std::size_t cidx = index_of(c);
                if (listed[cidx] != 0) {
                    set_error(error, "duplicate child link");
                    return false;
                }
                listed[cidx] = 1;
                stack.push_back(c);
            }
        }
        if (seen != alive_) {
            set_error(error, "unreachable live node");
            return false;
        }
        for (const std::size_t idx : order) {
            const Node* n = slots_[idx].node.get();
            if (n->id != root_ && listed[idx] == 0) {
                set_error(error, "parent does not link child");
                return false;
            }
        }
        for (auto it = order.rbegin(); it != order.rend(); ++it) {
            const std::size_t idx = *it;
            const Node* n = slots_[idx].node.get();
            Pages sum = n->self;
            for (const Id c : n->children) {
                sum = detail::sat_add(sum, sums[index_of(c)]);
            }
            sums[idx] = sum;
            if (sum != n->subtree) {
                set_error(error, "subtree usage mismatch");
                return false;
            }
        }
        return true;
    }

private:
    struct Node {
        Id id = kNoId;
        Id parent = kNoId;
        std::vector<Id> children;
        Pages self = 0;
        Pages subtree = 0;
        Config cfg{};
        Protection prot{};
        std::uint32_t depth = 0;
        std::int32_t oom_score_adj = 0;
        bool oom_group = false;
        RecursiveProt rec = RecursiveProt::Inherit;
        bool rec_effective = false;
        bool prot_dirty = true;
        bool usage_dirty = false;
    };

    struct Slot {
        std::unique_ptr<Node> node;
        std::uint32_t generation = 1;
        bool alive = false;
    };

    static constexpr std::uint64_t kIndexMask = 0xffffffffULL;

    std::vector<Slot> slots_;
    std::vector<std::uint32_t> free_slots_;
    std::vector<Id> dirty_;
    Id root_ = kNoId;
    std::size_t alive_ = 0;
    bool mount_recursive_prot_ = false;
    Generation generation_ = 1;
    std::size_t last_recompute_nodes_ = 0;
    Stats stats_{};

    static void set_error(std::string* error, const char* message)
    {
        if (error != nullptr) {
            *error = message;
        }
    }

    [[nodiscard]] static Id make_id(std::size_t index,
                                    std::uint32_t generation) noexcept
    {
        return (static_cast<Id>(generation) << 32) |
               (static_cast<Id>(index) + 1ULL);
    }

    [[nodiscard]] static std::size_t index_of(Id id) noexcept
    {
        return static_cast<std::size_t>((id & kIndexMask) - 1ULL);
    }

    [[nodiscard]] static std::uint32_t generation_of(Id id) noexcept
    {
        return static_cast<std::uint32_t>(id >> 32);
    }

    [[nodiscard]] Node* get(Id id) noexcept
    {
        if (id == kNoId) {
            return nullptr;
        }
        const std::uint64_t low = id & kIndexMask;
        if (low == 0) {
            return nullptr;
        }
        const std::size_t index = static_cast<std::size_t>(low - 1ULL);
        if (index >= slots_.size()) {
            return nullptr;
        }
        Slot& slot = slots_[index];
        if (!slot.alive || slot.generation != generation_of(id)) {
            return nullptr;
        }
        return slot.node.get();
    }

    [[nodiscard]] const Node* get(Id id) const noexcept
    {
        return const_cast<MemoryTree*>(this)->get(id);
    }

    [[nodiscard]] Id parent_of(Id id) const noexcept
    {
        const Node* n = get(id);
        return n == nullptr ? kNoId : n->parent;
    }

    Id allocate_node()
    {
        std::size_t index = 0;
        if (!free_slots_.empty()) {
            index = free_slots_.back();
            free_slots_.pop_back();
        } else {
            if (slots_.size() >= static_cast<std::size_t>(kIndexMask - 1ULL)) {
                return kNoId;
            }
            index = slots_.size();
            slots_.push_back(Slot{});
        }
        Slot& slot = slots_[index];
        slot.generation = static_cast<std::uint32_t>(slot.generation + 1U);
        if (slot.generation == 0) {
            slot.generation = 1;
        }
        slot.node = std::make_unique<Node>();
        slot.alive = true;
        Node* n = slot.node.get();
        n->id = make_id(index, slot.generation);
        // Newly created nodes are enqueued via mark_dirty_node()/mark_usage_change().
        n->prot_dirty = false;
        ++alive_;
        return n->id;
    }

    void destroy_slot(Id id)
    {
        if (id == kNoId) {
            return;
        }
        const std::size_t index = index_of(id);
        if (index >= slots_.size()) {
            return;
        }
        Slot& slot = slots_[index];
        if (!slot.alive || slot.generation != generation_of(id)) {
            return;
        }
        slot.alive = false;
        slot.node.reset();
        free_slots_.push_back(static_cast<std::uint32_t>(index));
        if (alive_ > 0) {
            --alive_;
        }
    }

    static void erase_child(Node* parent, Id id)
    {
        parent->children.erase(
            std::remove(parent->children.begin(), parent->children.end(), id),
            parent->children.end());
    }

    void add_usage_to_self_and_ancestors(Node* n, Pages delta)
    {
        if (delta == 0) {
            return;
        }
        for (Node* a = n; a != nullptr; a = get(a->parent)) {
            a->subtree = detail::sat_add(a->subtree, delta);
        }
    }

    void subtract_usage_from_self_and_ancestors(Node* n, Pages delta)
    {
        if (delta == 0) {
            return;
        }
        for (Node* a = n; a != nullptr; a = get(a->parent)) {
            a->subtree = (a->subtree >= delta) ? a->subtree - delta : 0;
        }
    }

    void add_usage_to_ancestors(Node* n, Pages delta)
    {
        add_usage_to_self_and_ancestors(get(n->parent), delta);
    }

    void subtract_usage_from_ancestors(Node* n, Pages delta)
    {
        subtract_usage_from_self_and_ancestors(get(n->parent), delta);
    }

    void refresh_depth(Node* top)
    {
        std::vector<Id> stack;
        stack.push_back(top->id);
        while (!stack.empty()) {
            const Id id = stack.back();
            stack.pop_back();
            Node* n = get(id);
            if (n == nullptr) {
                continue;
            }
            const Node* p = get(n->parent);
            n->depth = p == nullptr ? 0 : p->depth + 1;
            for (const Id c : n->children) {
                stack.push_back(c);
            }
        }
    }

    // Sum of min(usage, setting) over the direct children of p.
    [[nodiscard]] Pages children_setting_sum(const Node* p,
                                             Pages Config::*setting) const
    {
        Pages total = 0;
        for (const Id c : p->children) {
            const Node* cn = get(c);
            if (cn == nullptr) {
                continue;
            }
            total = detail::sat_add(
                total, std::min(cn->subtree, cn->cfg.*setting));
        }
        return total;
    }

    // Kernel effective_protection(): overcommit scaling first, then (only in
    // recursive mode) distribution of unclaimed "floating" protection in
    // proportion to each child's unprotected usage.
    [[nodiscard]] static Pages effective_protection(
        Pages usage, Pages parent_usage, Pages setting, Pages parent_effective,
        Pages siblings_protected, bool recursive_protection) noexcept
    {
        const Pages protected_usage = std::min(usage, setting);

        if (siblings_protected > parent_effective) {
            return detail::mul_div(protected_usage, parent_effective,
                                   siblings_protected);
        }

        Pages ep = protected_usage;
        if (!recursive_protection) {
            return ep;
        }

        if (parent_effective > siblings_protected &&
            parent_usage > siblings_protected && usage > protected_usage) {
            const Pages unclaimed = parent_effective - siblings_protected;
            const Pages unprotected = usage - protected_usage;
            const Pages total_unprotected = parent_usage - siblings_protected;
            ep = detail::sat_add(
                ep, detail::mul_div(unclaimed, unprotected, total_unprotected));
        }
        return ep;
    }

    void compute_one(Node* n)
    {
        Node* p = get(n->parent);
        if (n->rec == RecursiveProt::Inherit) {
            n->rec_effective =
                p == nullptr ? mount_recursive_prot_ : p->rec_effective;
        } else {
            n->rec_effective = (n->rec == RecursiveProt::On);
        }
        if (p == nullptr) {
            n->prot = Protection{0, 0};
            return;
        }
        const Pages usage = n->subtree;
        const Pages parent_usage = p->subtree;
        const Pages siblings_min = children_setting_sum(p, &Config::min);
        const Pages siblings_low = children_setting_sum(p, &Config::low);

        Protection out;
        if (p->id == root_) {
            // Rule 1: the first level below the (sub)tree root uses the
            // declared settings verbatim.  This is what makes protection
            // configuration safe to delegate.
            out.emin = n->cfg.min;
            out.elow = std::max(n->cfg.min, n->cfg.low);
        } else {
            out.emin = effective_protection(
                usage, parent_usage, n->cfg.min, p->prot.emin, siblings_min,
                n->rec_effective);
            const Pages low_value = effective_protection(
                usage, parent_usage, n->cfg.low, p->prot.elow, siblings_low,
                n->rec_effective);
            // memory.low can never undercut the hard protection.
            out.elow = std::max(out.emin, low_value);
        }
        n->prot = out;
    }

    void mark_dirty_node(Id id, bool usage_dirty)
    {
        Node* n = get(id);
        if (n == nullptr) {
            return;
        }
        n->usage_dirty = n->usage_dirty || usage_dirty;
        if (!n->prot_dirty) {
            n->prot_dirty = true;
            dirty_.push_back(id);
        }
    }

    // A usage change at "id" changes the subtree usage of every ancestor.
    // Each such ancestor may affect its children (parent_usage) and every
    // sibling of the path (children_min/low_usage).  Descendants are handled
    // lazily: recompute_dirty() cascades only when a protection value or the
    // inherited recursive flag actually changes.
    void mark_usage_change(Id id)
    {
        if (root_ == kNoId) {
            return;
        }
        Id a = id;
        while (a != kNoId) {
            Node* an = get(a);
            if (an == nullptr) {
                break;
            }
            mark_dirty_node(a, true);
            for (const Id c : an->children) {
                mark_dirty_node(c, false);
            }
            a = an->parent;
        }
    }

    // A setting change at "id" only changes the parent's children_min/low
    // sums, i.e. the protection of "id" and its siblings.  No ancestor's
    // protection depends on its children's settings.
    void mark_setting_change(Id id)
    {
        Node* n = get(id);
        if (n == nullptr) {
            return;
        }
        mark_dirty_node(id, false);
        Node* p = get(n->parent);
        if (p == nullptr) {
            return;
        }
        for (const Id c : p->children) {
            mark_dirty_node(c, false);
        }
    }

    // Children-before-parents order (reversed preorder).
    [[nodiscard]] std::vector<std::size_t> postorder_indices(Id from) const
    {
        std::vector<std::size_t> order;
        std::vector<Id> stack;
        stack.push_back(from);
        while (!stack.empty()) {
            const Id id = stack.back();
            stack.pop_back();
            const Node* n = get(id);
            if (n == nullptr) {
                continue;
            }
            order.push_back(index_of(id));
            for (const Id c : n->children) {
                stack.push_back(c);
            }
        }
        std::reverse(order.begin(), order.end());
        return order;
    }

    void rebuild_subtree_sums(const std::vector<std::size_t>& order,
                              const std::vector<Pages>& self_work,
                              std::vector<Pages>& sub_work) const
    {
        for (const std::size_t idx : order) {
            const Node* n = slots_[idx].node.get();
            Pages sum = self_work[idx];
            for (const Id c : n->children) {
                sum = detail::sat_add(sum, sub_work[index_of(c)]);
            }
            sub_work[idx] = sum;
        }
    }

    // avail[node] = pages that may be taken from this subtree without any
    // node in it dropping below its own guard.
    void compute_avail(const std::vector<std::size_t>& order,
                       const std::vector<Pages>& self_work,
                       const std::vector<Pages>& sub_work,
                       const std::vector<Pages>& guard,
                       std::vector<Pages>& avail) const
    {
        for (const std::size_t idx : order) {
            const Node* n = slots_[idx].node.get();
            if (sub_work[idx] <= guard[idx]) {
                avail[idx] = 0;
                continue;
            }
            const Pages capacity = sub_work[idx] - guard[idx];
            Pages inner = self_work[idx];
            for (const Id c : n->children) {
                inner = detail::sat_add(inner, avail[index_of(c)]);
            }
            avail[idx] = std::min(capacity, inner);
        }
    }

    void distribute(Pages quota, Id from, const std::vector<Pages>& avail,
                    std::vector<Pages>& self_work, ReclaimPhase phase,
                    ReclaimPlan& plan)
    {
        std::vector<std::pair<Id, Pages>> stack;
        stack.emplace_back(from, quota);
        std::vector<Pages> caps;
        std::vector<Pages> shares;
        while (!stack.empty()) {
            const Id id = stack.back().first;
            const Pages q = stack.back().second;
            stack.pop_back();
            if (q == 0) {
                continue;
            }
            Node* n = get(id);
            if (n == nullptr) {
                continue;
            }
            const std::size_t idx = index_of(id);
            caps.clear();
            caps.push_back(self_work[idx]);
            for (const Id c : n->children) {
                caps.push_back(avail[index_of(c)]);
            }
            detail::split_exact(q, caps, shares);
            if (shares[0] > 0) {
                self_work[idx] -= shares[0];
                plan.allocations.push_back(
                    ReclaimAllocation{id, shares[0], phase});
            }
            for (std::size_t i = 0; i < n->children.size(); ++i) {
                if (shares[i + 1] > 0) {
                    stack.emplace_back(n->children[i], shares[i + 1]);
                }
            }
        }
    }

    [[nodiscard]] std::int32_t subtree_max_score(Id from) const
    {
        std::int32_t best = -1000;
        std::vector<Id> stack;
        stack.push_back(from);
        while (!stack.empty()) {
            const Id id = stack.back();
            stack.pop_back();
            const Node* n = get(id);
            if (n == nullptr) {
                continue;
            }
            if (n->oom_score_adj > best) {
                best = n->oom_score_adj;
            }
            for (const Id c : n->children) {
                stack.push_back(c);
            }
        }
        return best;
    }

    void collect_oom_candidates(Id from,
                                std::vector<OomCandidate>& out) const
    {
        std::vector<Id> stack;
        stack.push_back(from);
        while (!stack.empty()) {
            const Id id = stack.back();
            stack.pop_back();
            const Node* n = get(id);
            if (n == nullptr) {
                continue;
            }
            if (n->oom_group) {
                if (n->subtree > 0) {
                    out.push_back(OomCandidate{id, true, n->subtree,
                                               subtree_max_score(id)});
                }
                continue;
            }
            if (n->self > 0) {
                out.push_back(OomCandidate{id, false, n->self,
                                           n->oom_score_adj});
            }
            for (const Id c : n->children) {
                stack.push_back(c);
            }
        }
        std::stable_sort(
            out.begin(), out.end(),
            [](const OomCandidate& a, const OomCandidate& b) {
                if (a.killable != b.killable) {
                    return a.killable > b.killable;
                }
                if (a.oom_score_adj != b.oom_score_adj) {
                    return a.oom_score_adj > b.oom_score_adj;
                }
                return a.unit < b.unit;
            });
    }
};

}  // namespace cgmem

#endif  // CGMEM_CGROUP_MEM_HPP
