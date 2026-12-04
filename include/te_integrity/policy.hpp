#pragma once

#include "te_integrity/common.hpp"

#include <cstdint>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <utility>

namespace te_integrity {

enum class PolicyFlag : std::uint32_t {
    CHKEXEC = 1u << 0u,
    CHKSHLIB = 1u << 1u,
    CHKSCRIPT = 1u << 2u,
    STOP_UNTRUSTED = 1u << 3u,
    STOP_ON_CHKFAIL = 1u << 4u,
    LOCK_KERN_POLICIES = 1u << 5u
};

constexpr std::uint32_t policy_flag_bits(PolicyFlag flag) noexcept {
    return static_cast<std::uint32_t>(flag);
}

constexpr std::uint32_t kSecureDefaultPolicyBits =
    policy_flag_bits(PolicyFlag::CHKEXEC) |
    policy_flag_bits(PolicyFlag::CHKSHLIB) |
    policy_flag_bits(PolicyFlag::CHKSCRIPT) |
    policy_flag_bits(PolicyFlag::STOP_UNTRUSTED) |
    policy_flag_bits(PolicyFlag::STOP_ON_CHKFAIL);

const char* to_string(PolicyFlag flag) noexcept;

struct PolicySnapshot {
    std::uint32_t flags = 0;
    bool locked = false;

    bool enabled(PolicyFlag flag) const noexcept {
        return (flags & policy_flag_bits(flag)) != 0;
    }
};

class TsdDatabase;

class PolicyState {
public:
    PolicyState();
    explicit PolicyState(std::uint32_t initial_flags);
    PolicyState(const PolicyState&) = delete;
    PolicyState& operator=(const PolicyState&) = delete;

    Status set(PolicyFlag flag, bool enabled);
    Status enable(PolicyFlag flag);
    Status disable(PolicyFlag flag);
    Status lock();

    bool is_enabled(PolicyFlag flag) const;
    bool is_locked() const;
    std::uint32_t bits() const;
    PolicySnapshot snapshot() const;

private:
    class MutationLease {
    public:
        MutationLease() = default;
        MutationLease(MutationLease&&) noexcept = default;
        MutationLease& operator=(MutationLease&&) noexcept = default;
        MutationLease(const MutationLease&) = delete;
        MutationLease& operator=(const MutationLease&) = delete;
        explicit MutationLease(std::shared_lock<std::shared_mutex> lock)
            : lock_(std::move(lock)) {}

    private:
        std::shared_lock<std::shared_mutex> lock_;
    };

    bool try_acquire_mutation(MutationLease& lease) const;

    mutable std::shared_mutex mutex_;
    std::uint32_t flags_ = kSecureDefaultPolicyBits;
    bool locked_ = false;

    friend class TsdDatabase;
};

}
