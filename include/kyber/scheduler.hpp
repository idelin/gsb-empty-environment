#pragma once

#include "kyber/domain.hpp"
#include "kyber/latency_histogram.hpp"
#include "kyber/regulator.hpp"
#include "kyber/token_pool.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>

namespace kyber {

// Convenience facade for embedding in a block-device submission/completion
// path.  Tokens are acquired before an I/O enters the driver queue and returned
// in the completion path; completion latency is fed back to the controller.
class KyberTokenScheduler {
public:
    struct Config {
        TokenPoolConfig tokens{};
        TokenRegulationConfig regulation{};
    };

    using Configuration = Config;

    KyberTokenScheduler()
        : KyberTokenScheduler(Config{})
    {
    }

    explicit KyberTokenScheduler(Config config)
        : pool_(config.tokens)
        , controller_(pool_, config.regulation)
    {
    }

    KyberTokenScheduler(const KyberTokenScheduler&) = delete;
    KyberTokenScheduler& operator=(const KyberTokenScheduler&) = delete;

    [[nodiscard]] bool try_acquire(Domain domain) noexcept
    {
        return pool_.try_acquire(domain);
    }

    [[nodiscard]] bool acquire(Domain domain)
    {
        return pool_.acquire(domain);
    }

    [[nodiscard]] bool acquire_for(Domain domain, Latency timeout)
    {
        return pool_.acquire_for(domain, timeout);
    }

    template <typename Rep, typename Period>
    [[nodiscard]] bool acquire_for(
        Domain domain, std::chrono::duration<Rep, Period> timeout)
    {
        return pool_.acquire_for(domain, timeout);
    }

    [[nodiscard]] bool release(Domain domain) noexcept
    {
        return pool_.release(domain);
    }

    // Completes one scheduled request.  Latency is only sampled when the token
    // return succeeds, which keeps the latency epoch and permit accounting in
    // lockstep.
    [[nodiscard]] bool complete(Domain domain, Latency latency) noexcept
    {
        if (!pool_.release(domain)) {
            return false;
        }
        (void)controller_.record_latency(domain, latency);
        return true;
    }

    template <typename Rep, typename Period>
    [[nodiscard]] bool complete(
        Domain domain, std::chrono::duration<Rep, Period> latency) noexcept
    {
        return complete(domain, std::chrono::duration_cast<Latency>(latency));
    }

    [[nodiscard]] bool finish(Domain domain, Latency latency) noexcept
    {
        return complete(domain, latency);
    }

    void evaluate_epoch() noexcept
    {
        controller_.evaluate_epoch();
    }

    void tick() noexcept
    {
        controller_.evaluate_epoch();
    }

    [[nodiscard]] MultiDomainTokenPool& token_pool() noexcept
    {
        return pool_;
    }

    [[nodiscard]] const MultiDomainTokenPool& token_pool() const noexcept
    {
        return pool_;
    }

    [[nodiscard]] AdaptiveTokenController& controller() noexcept
    {
        return controller_;
    }

    [[nodiscard]] const AdaptiveTokenController& controller() const noexcept
    {
        return controller_;
    }

    [[nodiscard]] int domain_tokens(Domain domain) const noexcept
    {
        return pool_.limit(domain);
    }

    [[nodiscard]] int available_tokens(Domain domain) const noexcept
    {
        return pool_.available(domain);
    }

    [[nodiscard]] RegulationState state(Domain domain) const noexcept
    {
        return controller_.state(domain);
    }

    [[nodiscard]] RegulationSnapshot regulation_snapshot() const noexcept
    {
        return controller_.snapshot();
    }

    [[nodiscard]] TokenPoolSnapshot token_snapshot() const noexcept
    {
        return pool_.snapshot();
    }

private:
    MultiDomainTokenPool pool_;
    AdaptiveTokenController controller_;
};

using KyberScheduler = KyberTokenScheduler;
using BlockScheduler = KyberTokenScheduler;
using MultiDomainTokenScheduler = KyberTokenScheduler;
using TokenScheduler = KyberTokenScheduler;

} // namespace kyber
