#pragma once

#include <cstdint>
#include <unordered_map>
#include <vector>

#include "zx/status.hpp"

namespace zx {

// Policy conditions modeled from ZX_POL_BASIC (subset relevant here).
enum zx_pol_condition_t : uint32_t {
    ZX_POL_BAD_HANDLE = 0,
    ZX_POL_WRONG_OBJECT = 1,
    ZX_POL_VMAR_WX = 2,
    ZX_POL_NEW_ANY = 3,
    ZX_POL_NEW_VMO = 4,
    ZX_POL_NEW_CHANNEL = 5,
    ZX_POL_NEW_EVENT = 6,
    ZX_POL_NEW_EVENTPAIR = 7,
    ZX_POL_NEW_PORT = 8,
    ZX_POL_NEW_SOCKET = 9,
    ZX_POL_NEW_FIFO = 10,
    ZX_POL_NEW_TIMER = 11,
    ZX_POL_NEW_PROCESS = 12,
    ZX_POL_NEW_PROFILE = 13,
    ZX_POL_AMBIENT_MARK_VMO_EXEC = 14,
};

enum zx_pol_action_t : uint32_t {
    ZX_POL_ACTION_ALLOW = 0,
    ZX_POL_ACTION_DENY = 1,
    ZX_POL_ACTION_KILL = 2,
    ZX_POL_ACTION_ALLOW_EXCEPTION = 3,
    ZX_POL_ACTION_DENY_EXCEPTION = 4,
};

enum zx_pol_override_t : uint32_t {
    ZX_POL_OVERRIDE_ALLOW = 0,
    ZX_POL_OVERRIDE_DENY = 1,
};

enum zx_policy_mode_t : uint32_t {
    ZX_POL_ABSOLUTE = 0, // all rules apply or the whole batch fails (rollback)
    ZX_POL_RELATIVE = 1, // conflicting rules are skipped, the rest apply
};

struct zx_policy_basic_v2_t {
    uint32_t condition;
    uint32_t action;    // zx_pol_action_t
    uint32_t override_; // zx_pol_override_t
};

// A node in the hierarchical job tree. Each job owns a ZX_POL_BASIC rule
// table; effective policy is resolved by walking up the ancestry.
//
// Locking semantics modeled after Zircon:
//  - An entry with a deny-class action and ZX_POL_OVERRIDE_DENY locks the
//    condition for the whole subtree: no descendant may install a more
//    permissive action for it, in either ABSOLUTE or RELATIVE mode.
//  - ABSOLUTE mode: if any rule in the batch conflicts with a locked
//    ancestor/self entry, the entire batch fails and nothing is applied.
//  - RELATIVE mode: conflicting rules are skipped; the rest are applied.
class Job {
public:
    explicit Job(Job* parent = nullptr) : parent_(parent) {}

    Job(const Job&) = delete;
    Job& operator=(const Job&) = delete;

    Job* parent() const { return parent_; }

    // Applies a batch of ZX_POL_BASIC rules.
    //
    // ABSOLUTE: returns ZX_ERR_ACCESS_DENIED (and applies nothing) if any
    // rule conflicts with a locked entry; ZX_ERR_INVALID_ARGS on duplicate
    // conditions within the batch.
    //
    // RELATIVE: applies non-conflicting rules, skips conflicting ones.
    // Returns ZX_OK; `*skipped` (if non-null) receives the skip count.
    zx_status_t set_policy_basic(zx_policy_mode_t mode,
                                 const std::vector<zx_policy_basic_v2_t>& rules,
                                 size_t* skipped = nullptr);

    // Effective action for `condition`: nearest ancestor's entry wins;
    // defaults to ZX_POL_ACTION_ALLOW when unset anywhere.
    zx_pol_action_t effective_action(uint32_t condition) const;

    // True if this job or any ancestor locks `condition` with a deny-class
    // action and ZX_POL_OVERRIDE_DENY.
    bool is_locked_deny(uint32_t condition) const;

    // True if this job has its own entry for `condition`.
    bool has_entry(uint32_t condition) const;

    void kill() { killed_ = true; }
    bool killed() const { return killed_; }

private:
    struct Entry {
        zx_pol_action_t action;
        zx_pol_override_t override_;
    };

    static bool is_deny_class(zx_pol_action_t a) {
        return a == ZX_POL_ACTION_DENY || a == ZX_POL_ACTION_KILL ||
               a == ZX_POL_ACTION_DENY_EXCEPTION;
    }

    // A rule conflicts if some entry in self-or-ancestors locks the condition
    // (deny-class + OVERRIDE_DENY) and the rule is more permissive (ALLOW or
    // ALLOW_EXCEPTION).
    bool conflicts_with_lock(const zx_policy_basic_v2_t& rule) const;

    Job* parent_;
    std::unordered_map<uint32_t, Entry> policies_;
    bool killed_ = false;
};

} // namespace zx
