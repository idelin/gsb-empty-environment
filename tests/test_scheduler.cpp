#include "kyber_token_scheduler.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const std::string& message)
{
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

using kyber::Domain;
using kyber::Latency;
using kyber::LatencyHistogram;
using kyber::RegulationState;
using kyber::SlidingEpochLatencyEstimator;
using kyber::TokenPoolConfig;

Latency us(std::int64_t value)
{
    return std::chrono::microseconds(value);
}

void test_histogram_p99_and_sliding_epochs()
{
    SlidingEpochLatencyEstimator::Config config;
    config.bucket_count = 4096U;
    config.bucket_width = us(1);
    config.epoch_samples = 100U;
    config.window_epochs = 4U;
    config.auto_advance = false;

    LatencyHistogram histogram(config);
    for (int index = 0; index < 95; ++index) {
        histogram.record(us(10));
    }
    for (int index = 0; index < 5; ++index) {
        histogram.record(us(2000));
    }

    const auto high = histogram.snapshot();
    check(high.samples == 100U, "histogram retained every sample");
    check(high.p99 >= us(1999), "p99 exposes a five percent tail");
    check(high.maximum >= us(2000), "maximum latency is tracked");

    histogram.advance_epoch();
    for (int index = 0; index < 100; ++index) {
        histogram.record(us(10));
    }
    histogram.advance_epoch();
    for (int index = 0; index < 100; ++index) {
        histogram.record(us(10));
    }
    histogram.advance_epoch();
    for (int index = 0; index < 100; ++index) {
        histogram.record(us(10));
    }
    histogram.advance_epoch();
    for (int index = 0; index < 100; ++index) {
        histogram.record(us(10));
    }

    const auto recovered = histogram.snapshot();
    check(recovered.samples == 400U, "sliding ring keeps exactly four epochs");
    check(recovered.p99 >= us(9) && recovered.p99 <= us(10),
          "old latency tail leaves the sliding window");
}

void test_reserve_floor_and_negative_leak()
{
    TokenPoolConfig config = TokenPoolConfig::uniform(0, 4, 2);
    kyber::MultiDomainTokenPool pool(config);

    for (Domain domain : kyber::kAllDomains) {
        check(pool.limit(domain) == 2, "zero requested depth lifts to reserve");
        check(pool.reserve_min_tokens(domain) == 2, "reserve is visible");
        check(pool.available(domain) == 2, "reserve tokens are grantable");
    }

    check(pool.try_acquire(Domain::Write), "first reserved write token");
    check(pool.try_acquire(Domain::Write), "second reserved write token");
    check(!pool.try_acquire(Domain::Write), "floor is still finite");
    check(pool.in_use(Domain::Write) == 2, "in-flight accounting is exact");

    check(pool.set_limit(Domain::Write, 0), "shrink clamped to reserve");
    check(pool.limit(Domain::Write) == 2, "shrink never crosses the floor");

    check(pool.release(Domain::Write), "first return");
    check(pool.release(Domain::Write), "second return");
    check(!pool.release(Domain::Write), "over-return is rejected");
    check(pool.in_use(Domain::Write) == 0, "over-return cannot go negative");

    const auto snapshot = pool.snapshot(Domain::Write);
    check(snapshot.rejected_releases == 1U, "over-return is counted");
    check(snapshot.in_use == 0, "snapshot cannot show negative in-flight");
}

void test_dynamic_depth_and_floor()
{
    TokenPoolConfig config;
    config.read = {8, 16, 2};
    config.write = {8, 16, 2};
    config.writeback = {8, 16, 2};
    kyber::MultiDomainTokenPool pool(config);

    for (int index = 0; index < 8; ++index) {
        check(pool.try_acquire(Domain::Write), "initial write permit");
    }
    check(!pool.try_acquire(Domain::Write), "initial limit is enforced");

    check(pool.set_limit(Domain::Write, 2), "lower write depth");
    check(pool.limit(Domain::Write) == 2, "write depth is two");
    check(!pool.try_acquire(Domain::Write),
          "draining outstanding permits cannot exceed new depth");

    for (int index = 0; index < 8; ++index) {
        check(pool.release(Domain::Write), "drain write permit");
    }
    check(pool.in_use(Domain::Write) == 0, "write drained");

    check(pool.try_acquire(Domain::Write), "first post-shrink permit");
    check(pool.try_acquire(Domain::Write), "second post-shrink permit");
    check(!pool.try_acquire(Domain::Write), "post-shrink depth is enforced");
    check(pool.release(Domain::Write), "release post-shrink permit");
    check(pool.release(Domain::Write), "release second post-shrink permit");

    check(pool.ReserveMinTokens(Domain::Write, 5),
          "raise write reserve");
    check(pool.limit(Domain::Write) >= 5,
          "reserve raise makes floor immediately reachable");
    check(pool.reserve_min_tokens(Domain::Write) == 5,
          "new reserve is installed");
}

void test_concurrent_token_accounting()
{
    TokenPoolConfig config = TokenPoolConfig::uniform(16, 32, 2);
    kyber::MultiDomainTokenPool pool(config);

    constexpr int thread_count = 8;
    constexpr int operations = 3000;
    std::atomic<int> errors{0};
    std::vector<std::thread> threads;
    threads.reserve(static_cast<std::size_t>(thread_count));
    for (int thread_index = 0; thread_index < thread_count; ++thread_index) {
        threads.emplace_back([&pool, &errors, thread_index]() {
            Domain domain = kyber::kAllDomains[
                static_cast<std::size_t>(thread_index % 3)];
            for (int operation = 0; operation < operations; ++operation) {
                if (!pool.acquire(domain)) {
                    errors.fetch_add(1);
                    continue;
                }
                if ((operation % 7) == 0 && operation > 0) {
                    std::this_thread::yield();
                }
                if (!pool.release(domain)) {
                    errors.fetch_add(1);
                }
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }

    check(errors.load() == 0, "every concurrent acquire balances a release");
    const auto snapshot = pool.snapshot();
    check(snapshot.total_in_use == 0, "concurrent stress drains all domains");
    for (const auto& domain : snapshot.domains) {
        check(domain.in_use == 0, "no domain leaked a token");
        check(domain.acquired == domain.released,
              "acquired and returned totals match");
        check(domain.rejected_releases == 0U, "no rejected concurrent return");
    }

    constexpr std::size_t expected_per_thread =
        static_cast<std::size_t>(operations);
    std::uint64_t expected_total = 0U;
    for (Domain domain : kyber::kAllDomains) {
        expected_total +=
            pool.snapshot(domain).acquired;
    }
    check(expected_total ==
              static_cast<std::uint64_t>(thread_count) *
                  static_cast<std::uint64_t>(expected_per_thread),
          "exactly one token was accounted per operation");
}

void test_strict_fifo_wake_order()
{
    TokenPoolConfig config;
    config.write = {1, 8, 1};
    kyber::MultiDomainTokenPool pool(config);
    check(pool.try_acquire(Domain::Write), "hold the only write token");

    constexpr int waiters = 5;
    std::mutex mutex;
    std::condition_variable condition;
    std::vector<int> order;
    std::array<bool, waiters> allow_release{};
    std::atomic<int> wake_errors{0};

    std::vector<std::thread> threads;
    threads.reserve(static_cast<std::size_t>(waiters));
    for (int index = 0; index < waiters; ++index) {
        threads.emplace_back([&, index]() {
            if (!pool.acquire(Domain::Write)) {
                wake_errors.fetch_add(1);
                return;
            }
            {
                std::lock_guard<std::mutex> lock(mutex);
                order.push_back(index);
                condition.notify_all();
            }
            std::unique_lock<std::mutex> lock(mutex);
            condition.wait(lock, [&allow_release, index]() {
                return allow_release[static_cast<std::size_t>(index)];
            });
            lock.unlock();
            if (!pool.release(Domain::Write)) {
                wake_errors.fetch_add(1);
            }
        });
        while (pool.pending_waiters(Domain::Write)
               < static_cast<std::size_t>(index + 1)) {
            std::this_thread::yield();
        }
    }

    check(pool.release(Domain::Write), "release initial write token");
    for (int index = 0; index < waiters; ++index) {
        std::unique_lock<std::mutex> lock(mutex);
        condition.wait(lock, [&order, index]() {
            return order.size() >= static_cast<std::size_t>(index + 1);
        });
        check(order[static_cast<std::size_t>(index)] == index,
              "wakeup follows waiter enqueue order");
        allow_release[static_cast<std::size_t>(index)] = true;
        condition.notify_all();
    }

    for (auto& thread : threads) {
        thread.join();
    }
    check(wake_errors.load() == 0, "all FIFO waiters acquired and released");
    check(pool.in_use(Domain::Write) == 0, "FIFO queue drains cleanly");
}

void test_timeout_removes_waiter()
{
    TokenPoolConfig config;
    config.writeback = {1, 4, 1};
    kyber::MultiDomainTokenPool pool(config);
    check(pool.try_acquire(Domain::Writeback), "exhaust writeback token");
    check(!pool.acquire_for(Domain::Writeback, std::chrono::milliseconds(30)),
          "timed waiter expires");
    check(pool.pending_waiters(Domain::Writeback) == 0U,
          "timed-out waiter is removed from the queue");
    check(pool.release(Domain::Writeback), "return exhausted token");
    check(pool.in_use(Domain::Writeback) == 0, "timeout did not leak");
}

TokenPoolConfig regulator_pool_config()
{
    TokenPoolConfig config;
    config.read = {32, 64, 2};
    config.write = {32, 64, 4};
    config.writeback = {32, 64, 2};
    return config;
}

kyber::TokenRegulationConfig regulator_config()
{
    kyber::TokenRegulationConfig config;
    config.targets.read = us(200);
    config.targets.write = us(2000);
    config.targets.writeback = us(5000);
    config.bad_enter_ratio = 1.0;
    config.great_enter_ratio = 0.75;
    config.bad_streak_epochs = 1U;
    config.great_streak_epochs = 2U;
    config.epoch_samples = 100U;
    config.recovery_step_tokens = 4;
    config.bad_step_divisor = 2;
    config.auto_evaluate = false;
    config.histogram_epochs = 4U;
    config.histogram_bucket_width = us(1);
    return config;
}

void feed_latency(kyber::AdaptiveTokenController& controller, Domain domain,
                  Latency latency, int count)
{
    for (int index = 0; index < count; ++index) {
        (void)controller.record_latency(domain, latency);
    }
}

void test_read_tail_protection_and_recovery()
{
    kyber::MultiDomainTokenPool pool(regulator_pool_config());
    kyber::AdaptiveTokenController controller(pool, regulator_config());

    feed_latency(controller, Domain::Read, us(1000), 100);
    controller.evaluate_epoch();

    check(controller.state(Domain::Read) == RegulationState::Bad,
          "read p99 breach enters Bad");
    check(pool.limit(Domain::Write) < 32,
          "read breach shrinks write depth immediately");
    check(pool.limit(Domain::Writeback) < 32,
          "read breach shrinks writeback depth immediately");
    check(pool.limit(Domain::Write) >= pool.reserve_min_tokens(Domain::Write),
          "write shrink respects starvation floor");
    check(pool.limit(Domain::Writeback)
              >= pool.reserve_min_tokens(Domain::Writeback),
          "writeback shrink respects starvation floor");

    const int suppressed_write = pool.limit(Domain::Write);
    const int suppressed_writeback = pool.limit(Domain::Writeback);

    for (int epoch = 0; epoch < 4; ++epoch) {
        feed_latency(controller, Domain::Read, us(20), 100);
        feed_latency(controller, Domain::Write, us(20), 100);
        feed_latency(controller, Domain::Writeback, us(20), 100);
    }
    controller.evaluate_epoch();
    controller.evaluate_epoch();
    check(pool.limit(Domain::Write) > suppressed_write,
          "stable read latency releases write depth gradually");
    check(pool.limit(Domain::Writeback) > suppressed_writeback,
          "stable read latency releases writeback depth gradually");
    check(controller.state(Domain::Write) == RegulationState::Great,
          "stable epochs reach Great");

    for (int epoch = 0; epoch < 10; ++epoch) {
        feed_latency(controller, Domain::Read, us(20), 100);
        feed_latency(controller, Domain::Write, us(20), 100);
        feed_latency(controller, Domain::Writeback, us(20), 100);
        controller.evaluate_epoch();
    }
    check(pool.limit(Domain::Write) >= 48,
          "write throughput recovers after sustained low read p99");
    check(pool.limit(Domain::Write) <= pool.max_tokens(Domain::Write),
          "recovery never crosses the configured ceiling");
}

void test_no_read_pressure_does_not_stick()
{
    kyber::MultiDomainTokenPool pool(regulator_pool_config());
    kyber::AdaptiveTokenController controller(pool, regulator_config());

    feed_latency(controller, Domain::Read, us(1000), 100);
    controller.evaluate_epoch();
    check(controller.state(Domain::Read) == RegulationState::Bad,
          "initial read burst enters Bad");
    const int suppressed_write = pool.limit(Domain::Write);

    for (int epoch = 0; epoch < 4; ++epoch) {
        feed_latency(controller, Domain::Write, us(200), 100);
        feed_latency(controller, Domain::Writeback, us(200), 100);
        controller.evaluate_epoch();
    }

    check(pool.limit(Domain::Write) > suppressed_write,
          "background traffic recovers when read pressure disappears");
    check(controller.state(Domain::Write) != RegulationState::Bad,
          "no stale read tail keeps writeback trapped in Bad");
}

void test_scheduler_facade_concurrency()
{
    kyber::KyberTokenScheduler::Config config;
    config.tokens = TokenPoolConfig::uniform(8, 16, 2);
    config.regulation.auto_evaluate = true;
    config.regulation.epoch_samples = 64U;
    config.regulation.targets.read = us(100);
    kyber::KyberTokenScheduler scheduler(config);

    std::atomic<int> errors{0};
    std::vector<std::thread> threads;
    for (int thread_index = 0; thread_index < 6; ++thread_index) {
        threads.emplace_back([&scheduler, &errors, thread_index]() {
            Domain domain = kyber::kAllDomains[
                static_cast<std::size_t>(thread_index % 3)];
            for (int operation = 0; operation < 500; ++operation) {
                if (!scheduler.acquire(domain)) {
                    errors.fetch_add(1);
                    continue;
                }
                Latency latency = domain == Domain::Read
                    ? us(20)
                    : us(200);
                if (!scheduler.complete(domain, latency)) {
                    errors.fetch_add(1);
                }
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }

    check(errors.load() == 0, "facade completes every scheduled request");
    const auto token_snapshot = scheduler.token_snapshot();
    check(token_snapshot.total_in_use == 0, "facade drains deliverable tokens");
    for (const auto& domain : token_snapshot.domains) {
        check(domain.acquired == domain.released,
              "facade token return accounting is exact");
    }
    const auto regulation = scheduler.regulation_snapshot();
    for (std::size_t index = 0U; index < kyber::kDomainCount; ++index) {
        check(regulation.limits[index] >= regulation.reserves[index],
              "facade keeps every domain above its reserve");
    }
}

} // namespace

int main()
{
    std::cout << "histogram\n";
    test_histogram_p99_and_sliding_epochs();
    std::cout << "reserve\n";
    test_reserve_floor_and_negative_leak();
    std::cout << "depth\n";
    test_dynamic_depth_and_floor();
    std::cout << "concurrent\n";
    test_concurrent_token_accounting();
    std::cout << "fifo\n";
    test_strict_fifo_wake_order();
    std::cout << "timeout\n";
    test_timeout_removes_waiter();
    std::cout << "protection\n";
    test_read_tail_protection_and_recovery();
    std::cout << "idle-recovery\n";
    test_no_read_pressure_does_not_stick();
    std::cout << "facade\n";
    test_scheduler_facade_concurrency();

    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }
    std::cout << "all kyber token scheduler tests passed\n";
    return 0;
}
