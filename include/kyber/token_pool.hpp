#pragma once

#include "kyber/domain.hpp"
#include "kyber/latency_histogram.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <utility>

namespace kyber {

struct DomainTokenLimits {
    int initial_tokens{16};
    int max_tokens{64};
    int reserve_min_tokens{1};
};

using DomainTokenConfig = DomainTokenLimits;

struct TokenPoolConfig {
    DomainTokenLimits read{16, 64, 1};
    DomainTokenLimits write{16, 64, 1};
    DomainTokenLimits writeback{16, 64, 1};

    static TokenPoolConfig uniform(int initial_tokens, int max_tokens,
                                   int reserve_min_tokens)
    {
        DomainTokenLimits limits{initial_tokens, max_tokens, reserve_min_tokens};
        TokenPoolConfig config;
        config.read = limits;
        config.write = limits;
        config.writeback = limits;
        return config;
    }
};

struct DomainTokenSnapshot {
    Domain domain{Domain::Read};
    int limit{0};
    int maximum{0};
    int reserve_min{0};
    int in_use{0};
    int available{0};
    std::size_t pending_waiters{0U};
    std::uint64_t acquired{0U};
    std::uint64_t released{0U};
    std::uint64_t rejected_releases{0U};
    std::uint64_t waits{0U};
    std::uint64_t timeouts{0U};
};

struct TokenPoolSnapshot {
    std::array<DomainTokenSnapshot, kDomainCount> domains{};
    int total_in_use{0};
    int total_available{0};

    [[nodiscard]] const DomainTokenSnapshot& domain(Domain value) const noexcept
    {
        return domains[domain_index(value)];
    }
};

// Token permits are independent per scheduling domain.  A domain's effective
// limit includes its starvation floor; reducing a limit therefore never makes
// the floor unreachable.  In-flight tokens acquired before a shrink are allowed
// to drain, while no new token is handed out until in_use falls below the new
// limit.
//
// Fast bookkeeping is performed with atomic counters; the wait queue itself is
// protected by a small per-domain mutex.  That keeps grant/return and FIFO
// hand-off linearizable without ever allowing a negative in-flight count.
class MultiDomainTokenPool {
public:
    using Config = TokenPoolConfig;
    using Limits = DomainTokenLimits;
    using Snapshot = TokenPoolSnapshot;

    MultiDomainTokenPool()
        : MultiDomainTokenPool(TokenPoolConfig{})
    {
    }

    explicit MultiDomainTokenPool(TokenPoolConfig config)
        : domains_{
              DomainState(normalize_limits(config.read)),
              DomainState(normalize_limits(config.write)),
              DomainState(normalize_limits(config.writeback)),
          }
    {
    }

    MultiDomainTokenPool(int read_tokens, int write_tokens, int writeback_tokens)
        : MultiDomainTokenPool(make_config(read_tokens, write_tokens, writeback_tokens))
    {
    }

    MultiDomainTokenPool(const MultiDomainTokenPool&) = delete;
    MultiDomainTokenPool& operator=(const MultiDomainTokenPool&) = delete;
    MultiDomainTokenPool(MultiDomainTokenPool&&) = delete;
    MultiDomainTokenPool& operator=(MultiDomainTokenPool&&) = delete;

    ~MultiDomainTokenPool()
    {
        shutdown();
    }

    [[nodiscard]] bool try_acquire(Domain domain) noexcept
    {
        if (!is_valid_domain(domain) || shutting_down_.load(std::memory_order_acquire)) {
            return false;
        }
        DomainState& state = state_for(domain);
        std::lock_guard<std::mutex> lock(state.mutex);
        if (shutting_down_.load(std::memory_order_relaxed)) {
            return false;
        }
        if (!state.waiters.empty()) {
            return false;
        }
        return take_token_locked(state);
    }

    [[nodiscard]] bool acquire(Domain domain)
    {
        if (!is_valid_domain(domain) || shutting_down_.load(std::memory_order_acquire)) {
            return false;
        }
        DomainState& state = state_for(domain);
        std::unique_lock<std::mutex> lock(state.mutex);

        if (shutting_down_.load(std::memory_order_relaxed)) {
            return false;
        }
        if (state.waiters.empty() && take_token_locked(state)) {
            return true;
        }

        auto waiter = std::make_shared<Waiter>();
        state.waiters.push_back(waiter);
        state.waits.fetch_add(1U, std::memory_order_relaxed);

        while (!waiter->granted) {
            if (shutting_down_.load(std::memory_order_relaxed)) {
                remove_waiter_locked(state, waiter.get());
                return false;
            }
            waiter->cv.wait(lock);
        }
        return true;
    }

    [[nodiscard]] bool acquire_for(Domain domain, Latency timeout)
    {
        if (timeout <= Latency::zero()) {
            return try_acquire(domain);
        }
        if (!is_valid_domain(domain) || shutting_down_.load(std::memory_order_acquire)) {
            return false;
        }

        DomainState& state = state_for(domain);
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        std::unique_lock<std::mutex> lock(state.mutex);

        if (shutting_down_.load(std::memory_order_relaxed)) {
            return false;
        }
        if (state.waiters.empty() && take_token_locked(state)) {
            return true;
        }

        auto waiter = std::make_shared<Waiter>();
        state.waiters.push_back(waiter);
        state.waits.fetch_add(1U, std::memory_order_relaxed);

        while (!waiter->granted) {
            if (shutting_down_.load(std::memory_order_relaxed)) {
                remove_waiter_locked(state, waiter.get());
                return false;
            }
            if (waiter->cv.wait_until(lock, deadline) == std::cv_status::timeout) {
                if (waiter->granted) {
                    break;
                }
                remove_waiter_locked(state, waiter.get());
                state.timeouts.fetch_add(1U, std::memory_order_relaxed);
                return false;
            }
        }
        return true;
    }

    template <typename Rep, typename Period>
    [[nodiscard]] bool acquire_for(
        Domain domain, std::chrono::duration<Rep, Period> timeout)
    {
        return acquire_for(domain, std::chrono::duration_cast<Latency>(timeout));
    }

    [[nodiscard]] bool try_acquire_for(Domain domain, Latency timeout)
    {
        return acquire_for(domain, timeout);
    }

    template <typename Rep, typename Period>
    [[nodiscard]] bool try_acquire_for(
        Domain domain, std::chrono::duration<Rep, Period> timeout)
    {
        return acquire_for(domain, std::chrono::duration_cast<Latency>(timeout));
    }

    // Returns exactly one permit.  An over-return is rejected and counted; it
    // can never wrap the unsigned bookkeeping or create extra tokens.
    [[nodiscard]] bool release(Domain domain) noexcept
    {
        if (!is_valid_domain(domain)) {
            return false;
        }
        DomainState& state = state_for(domain);
        std::lock_guard<std::mutex> lock(state.mutex);

        const int current = state.in_use.load(std::memory_order_relaxed);
        if (current <= 0) {
            state.rejected_releases.fetch_add(1U, std::memory_order_relaxed);
            return false;
        }
        state.in_use.fetch_sub(1, std::memory_order_acq_rel);
        state.released.fetch_add(1U, std::memory_order_relaxed);
        dispatch_waiters_locked(state);
        return true;
    }

    [[nodiscard]] bool return_token(Domain domain) noexcept
    {
        return release(domain);
    }

    [[nodiscard]] int limit(Domain domain) const noexcept
    {
        if (!is_valid_domain(domain)) {
            return 0;
        }
        return state_for(domain).limit.load(std::memory_order_acquire);
    }

    [[nodiscard]] int domain_tokens(Domain domain) const noexcept
    {
        return limit(domain);
    }

    [[nodiscard]] int DomainTokens(Domain domain) const noexcept
    {
        return limit(domain);
    }

    [[nodiscard]] int max_tokens(Domain domain) const noexcept
    {
        if (!is_valid_domain(domain)) {
            return 0;
        }
        return state_for(domain).maximum.load(std::memory_order_acquire);
    }

    [[nodiscard]] int reserve_min_tokens(Domain domain) const noexcept
    {
        if (!is_valid_domain(domain)) {
            return 0;
        }
        return state_for(domain).reserve_min.load(std::memory_order_acquire);
    }

    [[nodiscard]] int in_use(Domain domain) const noexcept
    {
        if (!is_valid_domain(domain)) {
            return 0;
        }
        return state_for(domain).in_use.load(std::memory_order_acquire);
    }

    [[nodiscard]] int InUse(Domain domain) const noexcept
    {
        return in_use(domain);
    }

    [[nodiscard]] int available(Domain domain) const noexcept
    {
        if (!is_valid_domain(domain)) {
            return 0;
        }
        const DomainState& state = state_for(domain);
        const int used = state.in_use.load(std::memory_order_acquire);
        const int active_limit = state.limit.load(std::memory_order_acquire);
        if (used >= active_limit) {
            return 0;
        }
        return active_limit - used;
    }

    [[nodiscard]] int available_tokens(Domain domain) const noexcept
    {
        return available(domain);
    }

    [[nodiscard]] int AvailableTokens(Domain domain) const noexcept
    {
        return available(domain);
    }

    [[nodiscard]] std::size_t pending_waiters(Domain domain) const noexcept
    {
        if (!is_valid_domain(domain)) {
            return 0U;
        }
        const DomainState& state = state_for(domain);
        std::lock_guard<std::mutex> lock(state.mutex);
        return state.waiters.size();
    }

    // Sets the requested domain depth, clamped to [reserve_min, max].  A
    // reduction affects new grants immediately; outstanding permits drain.
    bool set_limit(Domain domain, int requested_tokens) noexcept
    {
        if (!is_valid_domain(domain)) {
            return false;
        }
        DomainState& state = state_for(domain);
        std::lock_guard<std::mutex> lock(state.mutex);
        const int minimum = state.reserve_min.load(std::memory_order_relaxed);
        const int maximum = state.maximum.load(std::memory_order_relaxed);
        const int next = clamp_tokens(requested_tokens, minimum, maximum);
        const int previous = state.limit.exchange(next, std::memory_order_acq_rel);
        if (next > previous) {
            dispatch_waiters_locked(state);
        }
        return true;
    }

    bool set_domain_tokens(Domain domain, int requested_tokens) noexcept
    {
        return set_limit(domain, requested_tokens);
    }

    bool SetDomainTokens(Domain domain, int requested_tokens) noexcept
    {
        return set_limit(domain, requested_tokens);
    }

    // Raising a floor can also raise the ceiling and current limit so the
    // guarantee remains mechanically true.
    bool reserve_min_tokens(Domain domain, int minimum_tokens) noexcept
    {
        if (!is_valid_domain(domain)) {
            return false;
        }
        DomainState& state = state_for(domain);
        std::lock_guard<std::mutex> lock(state.mutex);
        const int next_minimum = std::max(1, minimum_tokens);
        int next_maximum = state.maximum.load(std::memory_order_relaxed);
        if (next_minimum > next_maximum) {
            next_maximum = next_minimum;
            state.maximum.store(next_maximum, std::memory_order_release);
        }
        state.reserve_min.store(next_minimum, std::memory_order_release);

        const int current = state.limit.load(std::memory_order_relaxed);
        if (current < next_minimum) {
            state.limit.store(next_minimum, std::memory_order_release);
            dispatch_waiters_locked(state);
        }
        return true;
    }

    bool ReserveMinTokens(Domain domain, int minimum_tokens) noexcept
    {
        return reserve_min_tokens(domain, minimum_tokens);
    }

    bool ReserveMinTokens(int read_minimum, int write_minimum,
                          int writeback_minimum) noexcept
    {
        return ReserveMinTokens(Domain::Read, read_minimum)
            && ReserveMinTokens(Domain::Write, write_minimum)
            && ReserveMinTokens(Domain::Writeback, writeback_minimum);
    }

    bool ReserveMinTokens(int minimum_tokens) noexcept
    {
        return ReserveMinTokens(minimum_tokens, minimum_tokens, minimum_tokens);
    }

    bool SetReserveMinTokens(Domain domain, int minimum_tokens) noexcept
    {
        return reserve_min_tokens(domain, minimum_tokens);
    }

    bool set_max_tokens(Domain domain, int maximum_tokens) noexcept
    {
        if (!is_valid_domain(domain)) {
            return false;
        }
        DomainState& state = state_for(domain);
        std::lock_guard<std::mutex> lock(state.mutex);
        const int minimum = state.reserve_min.load(std::memory_order_relaxed);
        const int next_maximum = std::max(minimum, maximum_tokens);
        state.maximum.store(next_maximum, std::memory_order_release);

        const int current = state.limit.load(std::memory_order_relaxed);
        if (current > next_maximum) {
            state.limit.store(next_maximum, std::memory_order_release);
        } else if (current < next_maximum) {
            dispatch_waiters_locked(state);
        }
        return true;
    }

    void wake_all() noexcept
    {
        for (Domain domain : kAllDomains) {
            DomainState& state = state_for(domain);
            std::lock_guard<std::mutex> lock(state.mutex);
            dispatch_waiters_locked(state);
        }
    }

    [[nodiscard]] DomainTokenSnapshot snapshot(Domain domain) const noexcept
    {
        DomainTokenSnapshot result;
        result.domain = domain;
        if (!is_valid_domain(domain)) {
            return result;
        }
        const DomainState& state = state_for(domain);
        std::lock_guard<std::mutex> lock(state.mutex);
        result.limit = state.limit.load(std::memory_order_acquire);
        result.maximum = state.maximum.load(std::memory_order_acquire);
        result.reserve_min = state.reserve_min.load(std::memory_order_acquire);
        result.in_use = state.in_use.load(std::memory_order_acquire);
        result.available = result.in_use >= result.limit
            ? 0
            : result.limit - result.in_use;
        result.pending_waiters = state.waiters.size();
        result.acquired = state.acquired.load(std::memory_order_relaxed);
        result.released = state.released.load(std::memory_order_relaxed);
        result.rejected_releases =
            state.rejected_releases.load(std::memory_order_relaxed);
        result.waits = state.waits.load(std::memory_order_relaxed);
        result.timeouts = state.timeouts.load(std::memory_order_relaxed);
        return result;
    }

    [[nodiscard]] TokenPoolSnapshot snapshot() const noexcept
    {
        TokenPoolSnapshot result;
        for (std::size_t index = 0U; index < kDomainCount; ++index) {
            result.domains[index] = snapshot(kAllDomains[index]);
            result.total_in_use += result.domains[index].in_use;
            result.total_available += result.domains[index].available;
        }
        return result;
    }

    void reset_statistics() noexcept
    {
        for (Domain domain : kAllDomains) {
            DomainState& state = state_for(domain);
            std::lock_guard<std::mutex> lock(state.mutex);
            state.acquired.store(0U, std::memory_order_relaxed);
            state.released.store(0U, std::memory_order_relaxed);
            state.rejected_releases.store(0U, std::memory_order_relaxed);
            state.waits.store(0U, std::memory_order_relaxed);
            state.timeouts.store(0U, std::memory_order_relaxed);
        }
    }

    void shutdown() noexcept
    {
        const bool already = shutting_down_.exchange(true, std::memory_order_acq_rel);
        if (already) {
            return;
        }
        for (Domain domain : kAllDomains) {
            DomainState& state = state_for(domain);
            std::lock_guard<std::mutex> lock(state.mutex);
            for (const auto& waiter : state.waiters) {
                waiter->cv.notify_all();
            }
        }
    }

private:
    struct Waiter {
        std::condition_variable cv;
        bool granted{false};
    };

    struct DomainState {
        explicit DomainState(DomainTokenLimits limits)
            : maximum(limits.max_tokens)
            , reserve_min(limits.reserve_min_tokens)
            , limit(limits.initial_tokens)
        {
        }

        std::atomic<int> maximum{1};
        std::atomic<int> reserve_min{1};
        std::atomic<int> limit{1};
        std::atomic<int> in_use{0};
        std::atomic<std::uint64_t> acquired{0U};
        std::atomic<std::uint64_t> released{0U};
        std::atomic<std::uint64_t> rejected_releases{0U};
        std::atomic<std::uint64_t> waits{0U};
        std::atomic<std::uint64_t> timeouts{0U};
        mutable std::mutex mutex;
        std::deque<std::shared_ptr<Waiter>> waiters;
    };

    [[nodiscard]] static int clamp_tokens(int value, int minimum, int maximum) noexcept
    {
        if (value < minimum) {
            return minimum;
        }
        if (value > maximum) {
            return maximum;
        }
        return value;
    }

    [[nodiscard]] static DomainTokenLimits normalize_limits(DomainTokenLimits limits) noexcept
    {
        limits.max_tokens = std::max(1, limits.max_tokens);
        limits.reserve_min_tokens = std::max(1, limits.reserve_min_tokens);
        if (limits.reserve_min_tokens > limits.max_tokens) {
            limits.max_tokens = limits.reserve_min_tokens;
        }
        limits.initial_tokens =
            clamp_tokens(limits.initial_tokens, limits.reserve_min_tokens,
                         limits.max_tokens);
        return limits;
    }

    [[nodiscard]] static TokenPoolConfig make_config(
        int read_tokens, int write_tokens, int writeback_tokens) noexcept
    {
        TokenPoolConfig config;
        config.read = DomainTokenLimits{
            read_tokens, std::max(1, read_tokens), 1
        };
        config.write = DomainTokenLimits{
            write_tokens, std::max(1, write_tokens), 1
        };
        config.writeback = DomainTokenLimits{
            writeback_tokens, std::max(1, writeback_tokens), 1
        };
        return config;
    }

    [[nodiscard]] DomainState& state_for(Domain domain) noexcept
    {
        return domains_[domain_index(domain)];
    }

    [[nodiscard]] const DomainState& state_for(Domain domain) const noexcept
    {
        return domains_[domain_index(domain)];
    }

    [[nodiscard]] static bool take_token_locked(DomainState& state) noexcept
    {
        const int used = state.in_use.load(std::memory_order_relaxed);
        const int active_limit = state.limit.load(std::memory_order_relaxed);
        if (used >= active_limit) {
            return false;
        }
        state.in_use.store(used + 1, std::memory_order_release);
        state.acquired.fetch_add(1U, std::memory_order_relaxed);
        return true;
    }

    static void remove_waiter_locked(DomainState& state, Waiter* waiter) noexcept
    {
        auto found = std::find_if(
            state.waiters.begin(), state.waiters.end(),
            [waiter](const std::shared_ptr<Waiter>& candidate) {
                return candidate.get() == waiter;
            });
        if (found != state.waiters.end()) {
            state.waiters.erase(found);
        }
    }

    static void dispatch_waiters_locked(DomainState& state) noexcept
    {
        while (!state.waiters.empty()) {
            const int used = state.in_use.load(std::memory_order_relaxed);
            const int active_limit = state.limit.load(std::memory_order_relaxed);
            if (used >= active_limit) {
                break;
            }
            auto waiter = state.waiters.front();
            state.waiters.pop_front();
            state.in_use.store(used + 1, std::memory_order_release);
            state.acquired.fetch_add(1U, std::memory_order_relaxed);
            waiter->granted = true;
            waiter->cv.notify_one();
        }
    }

    std::array<DomainState, kDomainCount> domains_;
    std::atomic<bool> shutting_down_{false};
};

using MultiDomainAtomicTokenPool = MultiDomainTokenPool;
using AtomicTokenPool = MultiDomainTokenPool;
using TokenPool = MultiDomainTokenPool;
using DomainTokenPool = MultiDomainTokenPool;

} // namespace kyber
