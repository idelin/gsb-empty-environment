#include "microdag/scheduler.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const char* expression, int line) {
    if (!condition) {
        std::fprintf(stderr, "STRESS CHECK FAILED: %s at line %d\n", expression, line);
        ++failures;
    }
}

#define CHECK(condition) check(static_cast<bool>(condition), #condition, __LINE__)

std::uint32_t next_random(std::uint32_t& state) noexcept {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

void test_random_dag(std::uint32_t task_count, unsigned worker_count) {
    microdag::Scheduler scheduler(microdag::SchedulerOptions{worker_count});
    std::vector<microdag::TaskHandle> handles;
    handles.reserve(task_count);
    std::atomic<std::uint64_t> executed{0};
    std::uint32_t random_state = 0x12345678U;

    for (std::uint32_t i = 0; i < task_count; ++i) {
        std::vector<microdag::TaskHandle> dependencies;
        const std::uint32_t predecessor_span = i < 8 ? i : 8;
        if (predecessor_span != 0) {
            const std::uint32_t dependency_count =
                1 + next_random(random_state) % predecessor_span;
            dependencies.reserve(dependency_count);
            for (std::uint32_t k = 0; k < dependency_count; ++k) {
                const std::uint32_t offset = next_random(random_state) % predecessor_span;
                dependencies.push_back(handles[i - 1 - offset]);
            }
        }

        handles.push_back(scheduler.submit(
            [&executed] { executed.fetch_add(1, std::memory_order_relaxed); },
            dependencies));
    }

    scheduler.drain();
    CHECK(executed.load() == task_count);
    scheduler.shutdown();
}

void test_dynamic_burst(unsigned worker_count) {
    constexpr unsigned root_count = 24;
    constexpr unsigned children_per_root = 2500;
    constexpr unsigned grandchildren_per_child = 4;

    microdag::Scheduler scheduler(microdag::SchedulerOptions{worker_count});
    std::atomic<std::uint64_t> leaves{0};

    for (unsigned root = 0; root < root_count; ++root) {
        scheduler.submit([&](microdag::TaskContext& context) {
            for (unsigned child = 0; child < children_per_root; ++child) {
                context.spawn([&](microdag::TaskContext& child_context) {
                    for (unsigned grandchild = 0;
                         grandchild < grandchildren_per_child;
                         ++grandchild) {
                        child_context.spawn([&] {
                            leaves.fetch_add(1, std::memory_order_relaxed);
                        });
                    }
                });
            }
        });
    }

    scheduler.drain();
    const std::uint64_t expected =
        static_cast<std::uint64_t>(root_count) * children_per_root *
        grandchildren_per_child;
    CHECK(leaves.load() == expected);
    scheduler.shutdown();
}

void test_reused_random_batches(unsigned rounds, std::uint32_t tasks_per_round,
                                unsigned worker_count) {
    microdag::Scheduler scheduler(microdag::SchedulerOptions{worker_count});
    std::atomic<std::uint64_t> executed{0};

    for (unsigned round = 0; round < rounds; ++round) {
        std::vector<microdag::TaskHandle> handles;
        handles.reserve(tasks_per_round);
        std::uint32_t random_state = 0x9e3779b9U ^ round;

        for (std::uint32_t i = 0; i < tasks_per_round; ++i) {
            std::vector<microdag::TaskHandle> dependencies;
            if (i != 0) {
                const std::uint32_t span = std::min<std::uint32_t>(i, 6);
                const std::uint32_t count = 1 + next_random(random_state) % span;
                for (std::uint32_t k = 0; k < count; ++k) {
                    dependencies.push_back(handles[i - 1 - next_random(random_state) % span]);
                }
            }

            handles.push_back(scheduler.submit(
                [&executed] { executed.fetch_add(1, std::memory_order_relaxed); },
                dependencies));
        }
        scheduler.drain();
    }

    CHECK(executed.load() == static_cast<std::uint64_t>(rounds) * tasks_per_round);
    const microdag::SchedulerStats stats = scheduler.stats();
    CHECK(stats.reused_task_slots > 0);
    CHECK(stats.reused_edge_slots > 0);
    scheduler.shutdown();
}

void test_concurrent_dynamic_wake_storm(unsigned worker_count) {
    constexpr unsigned producer_count = 8;
    constexpr std::uint64_t tasks_per_producer = 12000;
    microdag::Scheduler scheduler(microdag::SchedulerOptions{worker_count});
    std::atomic<std::uint64_t> executed{0};

    std::vector<std::thread> producers;
    producers.reserve(producer_count);
    for (unsigned producer = 0; producer < producer_count; ++producer) {
        producers.emplace_back([&] {
            for (std::uint64_t i = 0; i < tasks_per_producer; ++i) {
                scheduler.submit([&, i](microdag::TaskContext& context) {
                    executed.fetch_add(1, std::memory_order_relaxed);
                    if ((i & 31U) == 0) {
                        context.spawn([&] {
                            executed.fetch_add(1, std::memory_order_relaxed);
                        });
                    }
                });
            }
        });
    }

    for (std::thread& producer : producers) {
        producer.join();
    }
    scheduler.drain();

    const std::uint64_t base = producer_count * tasks_per_producer;
    const std::uint64_t extra =
        static_cast<std::uint64_t>(producer_count) * (tasks_per_producer / 32);
    CHECK(executed.load() == base + extra);
    scheduler.shutdown();
}

}  // namespace

int main(int argc, char** argv) {
    unsigned worker_count = 8;
    std::uint32_t random_tasks = 60000;
    unsigned batch_rounds = 12;
    std::uint32_t batch_tasks = 6000;

    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--workers" && i + 1 < argc) {
            worker_count = static_cast<unsigned>(std::strtoul(argv[++i], nullptr, 10));
        } else if (argument == "--random-tasks" && i + 1 < argc) {
            random_tasks = static_cast<std::uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (argument == "--batch-rounds" && i + 1 < argc) {
            batch_rounds = static_cast<unsigned>(std::strtoul(argv[++i], nullptr, 10));
        } else if (argument == "--batch-tasks" && i + 1 < argc) {
            batch_tasks = static_cast<std::uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        }
    }

    test_random_dag(random_tasks, worker_count);
    test_dynamic_burst(worker_count);
    test_reused_random_batches(batch_rounds, batch_tasks, worker_count);
    test_concurrent_dynamic_wake_storm(worker_count);

    if (failures == 0) {
        std::puts("microdag stress tests passed");
        return EXIT_SUCCESS;
    }
    std::fprintf(stderr, "%d stress check(s) failed\n", failures);
    return EXIT_FAILURE;
}
