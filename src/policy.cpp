#include "te_integrity/policy.hpp"

#include <shared_mutex>

namespace te_integrity {

const char* to_string(PolicyFlag flag) noexcept {
    switch (flag) {
    case PolicyFlag::CHKEXEC:
        return "CHKEXEC";
    case PolicyFlag::CHKSHLIB:
        return "CHKSHLIB";
    case PolicyFlag::CHKSCRIPT:
        return "CHKSCRIPT";
    case PolicyFlag::STOP_UNTRUSTED:
        return "STOP_UNTRUSTED";
    case PolicyFlag::STOP_ON_CHKFAIL:
        return "STOP_ON_CHKFAIL";
    case PolicyFlag::LOCK_KERN_POLICIES:
        return "LOCK_KERN_POLICIES";
    }
    return "UNKNOWN_POLICY_FLAG";
}

PolicyState::PolicyState() = default;

PolicyState::PolicyState(std::uint32_t initial_flags)
    : flags_(initial_flags),
      locked_((initial_flags & policy_flag_bits(PolicyFlag::LOCK_KERN_POLICIES)) != 0) {}

Status PolicyState::set(PolicyFlag flag, bool enabled) {
    std::unique_lock<std::shared_mutex> lock(mutex_);

    if (flag == PolicyFlag::LOCK_KERN_POLICIES) {
        if (!enabled) {
            return Status(ErrorCode::PolicyLocked,
                          "LOCK_KERN_POLICIES is one-way and cannot be cleared",
                          0);
        }
        locked_ = true;
        flags_ |= policy_flag_bits(flag);
        return Status::success();
    }

    if (locked_ && !enabled) {
        return Status(ErrorCode::PolicyLocked,
                      "policy is locked by LOCK_KERN_POLICIES; disabling " +
                          std::string(to_string(flag)) + " is rejected",
                      0);
    }

    if (enabled) {
        flags_ |= policy_flag_bits(flag);
    } else {
        flags_ &= ~policy_flag_bits(flag);
    }
    return Status::success();
}

Status PolicyState::enable(PolicyFlag flag) {
    return set(flag, true);
}

Status PolicyState::disable(PolicyFlag flag) {
    return set(flag, false);
}

Status PolicyState::lock() {
    return set(PolicyFlag::LOCK_KERN_POLICIES, true);
}

bool PolicyState::is_enabled(PolicyFlag flag) const {
    std::shared_lock<std::shared_mutex> lock(mutex_);
    return (flags_ & policy_flag_bits(flag)) != 0;
}

bool PolicyState::is_locked() const {
    std::shared_lock<std::shared_mutex> lock(mutex_);
    return locked_;
}

std::uint32_t PolicyState::bits() const {
    std::shared_lock<std::shared_mutex> lock(mutex_);
    return flags_;
}

PolicySnapshot PolicyState::snapshot() const {
    std::shared_lock<std::shared_mutex> lock(mutex_);
    return PolicySnapshot{flags_, locked_};
}

bool PolicyState::try_acquire_mutation(MutationLease& lease) const {
    std::shared_lock<std::shared_mutex> lock(mutex_);
    if (locked_) {
        return false;
    }
    lease = MutationLease(std::move(lock));
    return true;
}

}
