#include "zx/policy.hpp"

#include <unordered_set>

namespace zx {

bool Job::conflicts_with_lock(const zx_policy_basic_v2_t& rule) const {
    const auto action = static_cast<zx_pol_action_t>(rule.action);
    const bool relaxes = action == ZX_POL_ACTION_ALLOW ||
                         action == ZX_POL_ACTION_ALLOW_EXCEPTION;
    if (!relaxes) {
        return false;
    }
    for (const Job* j = this; j != nullptr; j = j->parent_) {
        auto it = j->policies_.find(rule.condition);
        if (it != j->policies_.end() &&
            it->second.override_ == ZX_POL_OVERRIDE_DENY &&
            is_deny_class(it->second.action)) {
            return true;
        }
    }
    return false;
}

zx_status_t Job::set_policy_basic(zx_policy_mode_t mode,
                                  const std::vector<zx_policy_basic_v2_t>& rules,
                                  size_t* skipped) {
    if (skipped != nullptr) {
        *skipped = 0;
    }
    // Reject duplicate conditions within a single batch.
    std::unordered_set<uint32_t> seen;
    for (const auto& r : rules) {
        if (!seen.insert(r.condition).second) {
            return ZX_ERR_INVALID_ARGS;
        }
    }

    if (mode == ZX_POL_ABSOLUTE) {
        // Validate the whole batch first; any conflict rolls back everything.
        for (const auto& r : rules) {
            if (conflicts_with_lock(r)) {
                return ZX_ERR_ACCESS_DENIED;
            }
        }
        for (const auto& r : rules) {
            policies_[r.condition] = Entry{static_cast<zx_pol_action_t>(r.action),
                                           static_cast<zx_pol_override_t>(r.override_)};
        }
        return ZX_OK;
    }

    // ZX_POL_RELATIVE: apply what we can, skip what conflicts.
    size_t skip_count = 0;
    for (const auto& r : rules) {
        if (conflicts_with_lock(r)) {
            ++skip_count;
            continue;
        }
        policies_[r.condition] = Entry{static_cast<zx_pol_action_t>(r.action),
                                       static_cast<zx_pol_override_t>(r.override_)};
    }
    if (skipped != nullptr) {
        *skipped = skip_count;
    }
    return ZX_OK;
}

zx_pol_action_t Job::effective_action(uint32_t condition) const {
    for (const Job* j = this; j != nullptr; j = j->parent_) {
        auto it = j->policies_.find(condition);
        if (it != j->policies_.end()) {
            return it->second.action;
        }
    }
    return ZX_POL_ACTION_ALLOW;
}

bool Job::is_locked_deny(uint32_t condition) const {
    for (const Job* j = this; j != nullptr; j = j->parent_) {
        auto it = j->policies_.find(condition);
        if (it != j->policies_.end() &&
            it->second.override_ == ZX_POL_OVERRIDE_DENY &&
            is_deny_class(it->second.action)) {
            return true;
        }
    }
    return false;
}

bool Job::has_entry(uint32_t condition) const {
    return policies_.find(condition) != policies_.end();
}

} // namespace zx
