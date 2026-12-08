#include "microdag/scheduler.hpp"

#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <span>
#include <thread>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const char* expression, const char* file, int line) {
    if (!condition) {
        std::fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, file, line);
        ++failures;
    }
}

#define CHECK(condition) check(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

std::span<const microdag::TaskHandle> one_dependency(const microdag::TaskHandle& handle) {
    return std::span<const microdag::TaskHandle>(&handle, 1);
}

void test_chain_order() {
    constexpr std::uint32_t task_count = 4000;
    microdag::Scheduler scheduler(microdag::SchedulerOptions{4});

    std::vector<std::uint32_t> order;
    order.reserve(task_count);
    std::mutex order_mutex;

    microdag::TaskHandle previous;
    for (std::uint32_t i = 0; i < task_count; ++i) {
        previous = scheduler.submit(
            [i, &order, &order_mutex] {
                std::lock_guard<std::mutex> lock(order_mutex);
                order.push_back(i);
            },
            previous.valid() ? one_dependency(previous) : std::span<const microdag::TaskHandle>{});
    }

    scheduler.drain();
    CHECK(order.size() == task_count);
    for (std::uint32_t i = 0; i < order.size(); ++i) {
        CHECK(order[i] == i);
    }
    scheduler.shutdown();
}

void test_diamond_join() {
    microdag::Scheduler scheduler(microdag::SchedulerOptions{4});
    std::atomic<int> root_count{0};
    std::atomic<int> left_count{0};
    std::atomic<int> right_count{0};
    std::atomic<int> join_count{0};
    std::atomic<bool> left_before_join{false};
    std::atomic<bool> right_before_join{false};

    const microdag::TaskHandle root =
        scheduler.submit([&] { root_count.fetch_add(1, std::memory_order_relaxed); });
    const microdag::TaskHandle left =
        scheduler.submit([&] {
            left_count.fetch_add(1, std::memory_order_relaxed);
        }, one_dependency(root));
    const microdag::TaskHandle right =
        scheduler.submit([&] {
            right_count.fetch_add(1, std::memory_order_relaxed);
        }, one_dependency(root));

    std::array<microdag::TaskHandle, 2> join_dependencies{left, right};
    const microdag::TaskHandle join = scheduler.submit([&] {
        left_before_join.store(left_count.load(std::memory_order_acquire) == 1,
                               std::memory_order_relaxed);
        right_before_join.store(right_count.load(std::memory_order_acquire) == 1,
                                std::memory_order_relaxed);
        join_count.fetch_add(1, std::memory_order_relaxed);
    }, join_dependencies);

    scheduler.drain();
    CHECK(root_count.load() == 1);
    CHECK(left_count.load() == 1);
    CHECK(right_count.load() == 1);
    CHECK(join_count.load() == 1);
    CHECK(left_before_join.load());
    CHECK(right_before_join.load());
    CHECK(join.valid());
}

void test_dynamic_spawn_tree() {
    microdag::Scheduler scheduler(microdag::SchedulerOptions{8});
    std::atomic<std::uint64_t> leaf_count{0};
    constexpr int first_level = 2000;
    constexpr int second_level = 8;

    scheduler.submit([&](microdag::TaskContext& context) {
        for (int i = 0; i < first_level; ++i) {
            context.spawn([&](microdag::TaskContext& child) {
                for (int j = 0; j < second_level; ++j) {
                    child.spawn([&] {
                        leaf_count.fetch_add(1, std::memory_order_relaxed);
                    });
                }
            });
        }
    });

    scheduler.drain();
    CHECK(leaf_count.load() == static_cast<std::uint64_t>(first_level) * second_level);
}

void test_concurrent_submitters() {
    constexpr unsigned producer_count = 8;
    constexpr std::uint64_t tasks_per_producer = 5000;
    microdag::Scheduler scheduler(microdag::SchedulerOptions{8});
    std::atomic<std::uint64_t> executed{0};

    std::vector<std::thread> producers;
    producers.reserve(producer_count);
    for (unsigned producer = 0; producer < producer_count; ++producer) {
        producers.emplace_back([&] {
            for (std::uint64_t i = 0; i < tasks_per_producer; ++i) {
                scheduler.submit([&] {
                    executed.fetch_add(1, std::memory_order_relaxed);
                });
            }
        });
    }

    for (std::thread& producer : producers) {
        producer.join();
    }
    scheduler.drain();
    CHECK(executed.load() == producer_count * tasks_per_producer);

    const microdag::SchedulerStats stats = scheduler.stats();
    CHECK(stats.submitted_tasks == producer_count * tasks_per_producer);
    CHECK(stats.completed_tasks == producer_count * tasks_per_producer);
    scheduler.shutdown();
}

void test_slot_reuse_across_batches() {
    constexpr unsigned rounds = 24;
    constexpr std::uint32_t tasks_per_round = 8000;
    microdag::Scheduler scheduler(microdag::SchedulerOptions{8});

    for (unsigned round = 0; round < rounds; ++round) {
        std::atomic<std::uint64_t> count{0};
        microdag::TaskHandle previous;
        for (std::uint32_t i = 0; i < tasks_per_round; ++i) {
            previous = scheduler.submit([&, i] {
                if ((i & 1U) == 0) {
                    count.fetch_add(1, std::memory_order_relaxed);
                }
            }, previous.valid() ? one_dependency(previous)
                                : std::span<const microdag::TaskHandle>{});
        }
        scheduler.drain();
        CHECK(count.load() == tasks_per_round / 2);
    }

    const microdag::SchedulerStats stats = scheduler.stats();
    CHECK(stats.completed_tasks == static_cast<std::uint64_t>(rounds) * tasks_per_round);
    CHECK(stats.reused_task_slots > 0);
    scheduler.shutdown();
}

void test_explicit_shutdown_drains() {
    constexpr std::uint64_t task_count = 20000;
    std::atomic<std::uint64_t> executed{0};
    {
        microdag::Scheduler scheduler(microdag::SchedulerOptions{6});
        for (std::uint64_t i = 0; i < task_count; ++i) {
            scheduler.submit([&] {
                executed.fetch_add(1, std::memory_order_relaxed);
            });
        }
        scheduler.shutdown();
        CHECK(executed.load() == task_count);
    }
    CHECK(executed.load() == task_count);
}

}  // namespace

int main() {
    test_chain_order();
    test_diamond_join();
    test_dynamic_spawn_tree();
    test_concurrent_submitters();
    test_slot_reuse_across_batches();
    test_explicit_shutdown_drains();

    if (failures == 0) {
        std::puts("microdag correctness tests passed");
        return EXIT_SUCCESS;
    }
    std::fprintf(stderr, "%d correctness check(s) failed\n", failures);
    return EXIT_FAILURE;
}
