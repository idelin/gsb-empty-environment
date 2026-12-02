#include "gsb/timing_wheel.hpp"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <map>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

namespace tw = gsb::timing_wheel;
using Time = std::uint64_t;

namespace {

int g_failures = 0;

#define CHECK(condition)                                                                          \
    do {                                                                                         \
        if (!(condition)) {                                                                      \
            std::cerr << "CHECK failed: " #condition " at " << __FILE__ << ':' << __LINE__       \
                      << '\n';                                                                   \
            ++g_failures;                                                                        \
            return 1;                                                                            \
        }                                                                                        \
    } while (0)

struct ReferenceTask {
    std::uint64_t id = 0;
    std::uint64_t sequence = 0;
    Time deadline = 0;
    bool active = true;
};

class ReferenceScheduler {
public:
    Time now = 0;
    std::uint64_t next_id = 1;
    std::uint64_t next_sequence = 1;
    std::unordered_map<std::uint64_t, ReferenceTask> tasks;
    std::map<std::pair<Time, std::uint64_t>, std::uint64_t> pending;

    std::uint64_t schedule(Time delay) {
        const Time deadline = now + delay;
        const std::uint64_t id = next_id++;
        const std::uint64_t sequence = next_sequence++;
        tasks.emplace(id, ReferenceTask{id, sequence, deadline, true});
        pending.emplace(std::make_pair(deadline, sequence), id);
        return id;
    }

    void cancel(std::uint64_t id) {
        auto found = tasks.find(id);
        if (found == tasks.end() || !found->second.active) {
            return;
        }
        const ReferenceTask& task = found->second;
        pending.erase(std::make_pair(task.deadline, task.sequence));
        found->second.active = false;
    }

    void reschedule(std::uint64_t id, Time delay) {
        auto found = tasks.find(id);
        if (found == tasks.end() || !found->second.active) {
            return;
        }
        ReferenceTask& task = found->second;
        pending.erase(std::make_pair(task.deadline, task.sequence));
        task.deadline = now + delay;
        task.sequence = next_sequence++;
        task.active = true;
        pending.emplace(std::make_pair(task.deadline, task.sequence), id);
    }

    std::vector<std::uint64_t> advance(Time target) {
        std::vector<std::uint64_t> due;
        while (!pending.empty()) {
            auto first = pending.begin();
            if (first->first.first > target) {
                break;
            }
            const std::uint64_t id = first->second;
            pending.erase(first);
            auto task = tasks.find(id);
            if (task == tasks.end() || !task->second.active) {
                continue;
            }
            task->second.active = false;
            due.push_back(id);
        }
        now = target;
        return due;
    }

    bool active(std::uint64_t id) const {
        auto found = tasks.find(id);
        return found != tasks.end() && found->second.active;
    }
};

struct Binding {
    std::uint64_t reference_id;
    tw::TimerHandle handle;
};

struct StressState {
    std::vector<Time> deadlines;
    std::vector<Time> fired_times;
    std::vector<std::uint8_t> seen;
};

Time random_delay(std::mt19937_64& rng, std::uint64_t maximum) {
    static const Time boundaries[] = {
        0,   1,   2,   3,   4,   7,   8,   15,   16,   17,
        31,  32,  33,  63,  64,  65,  127, 128, 129, 255,
        256, 257, 511, 512, 513, 1023, 1024, 1025, 4095, 4096,
        4097, 65535, 65536, 65537, 1ULL << 20, 1ULL << 24, 1ULL << 32};
    switch (rng() % 12) {
    case 0:
    case 1:
    case 2:
        return boundaries[rng() % (sizeof(boundaries) / sizeof(boundaries[0]))];
    case 3:
        return rng() % 32;
    case 4:
        return rng() % 256;
    case 5:
        return rng() % 4096;
    case 6:
        return rng() % 100000;
    default:
        return rng() % (maximum + 1);
    }
}

Time random_jump(std::mt19937_64& rng, std::uint64_t maximum) {
    switch (rng() % 10) {
    case 0:
        return 0;
    case 1:
        return 1;
    case 2:
        return rng() % 16;
    case 3:
        return 16;
    case 4:
        return 256;
    case 5:
        return 4096;
    case 6:
        return 1u << 20;
    default:
        return rng() % (maximum + 1);
    }
}

int run_fuzz_scenario(std::uint64_t seed,
                      std::size_t slot_count,
                      std::size_t level_count,
                      Time maximum_delay,
                      int steps) {
    std::mt19937_64 rng(seed);
    tw::TimingWheel<Time> wheel(slot_count, level_count);
    wheel.reserve_nodes(static_cast<std::size_t>(steps) * 8 + 128);

    ReferenceScheduler reference;
    std::vector<Binding> bindings;
    std::vector<std::uint64_t> actual;

    for (int step = 0; step < steps; ++step) {
        const int mutation_count = 1 + static_cast<int>(rng() % 5);
        for (int mutation = 0; mutation < mutation_count; ++mutation) {
            const int operation = bindings.empty() ? 0 : static_cast<int>(rng() % 10);

            if (operation < 4) {
                const Time delay = random_delay(rng, maximum_delay);
                const std::uint64_t reference_id = reference.schedule(delay);
                tw::TimerHandle handle = wheel.schedule_after(
                    delay, [reference_id, &actual](tw::TimerHandle) {
                        actual.push_back(reference_id);
                    });
                CHECK(handle.valid());
                bindings.push_back({reference_id, handle});
            } else if (operation < 7) {
                const std::size_t index = rng() % bindings.size();
                Binding binding = bindings[index];
                CHECK(wheel.cancel(binding.handle));
                reference.cancel(binding.reference_id);
                bindings[index] = bindings.back();
                bindings.pop_back();
            } else {
                const std::size_t index = rng() % bindings.size();
                Binding& binding = bindings[index];
                const Time delay = random_delay(rng, maximum_delay);
                reference.reschedule(binding.reference_id, delay);
                CHECK(wheel.reschedule_after(binding.handle, delay));
            }
        }

        if (step % 25 == 0) {
            const std::string error = wheel.diagnose();
            if (!error.empty()) {
                std::cerr << "diagnose seed=" << seed << " step=" << step << ": "
                          << error << '\n';
                return 1;
            }
            CHECK(wheel.active_count() == bindings.size());
        }

        const Time jump = random_jump(rng, maximum_delay);
        const Time target = reference.now + jump;
        std::vector<std::uint64_t> expected = reference.advance(target);
        actual.clear();
        wheel.advance_to(target);

        if (actual != expected) {
            std::cerr << "order mismatch seed=" << seed << " slots=" << slot_count
                      << " levels=" << level_count << " step=" << step << " target="
                      << target << " actual=" << actual.size()
                      << " expected=" << expected.size() << '\n';
            const std::size_t limit = std::min<std::size_t>({actual.size(), expected.size(), 32});
            for (std::size_t i = 0; i < limit; ++i) {
                std::cerr << "  [" << i << "] actual=" << actual[i]
                          << " expected=" << expected[i] << '\n';
            }
            return 1;
        }

        std::vector<Binding> live;
        live.reserve(bindings.size());
        for (const Binding& binding : bindings) {
            if (reference.active(binding.reference_id)) {
                live.push_back(binding);
            }
        }
        bindings.swap(live);
        CHECK(wheel.now() == target);
        CHECK(reference.now == target);
        CHECK(wheel.active_count() == bindings.size());
    }

    const std::string error = wheel.diagnose();
    if (!error.empty()) {
        std::cerr << "final diagnose seed=" << seed << ": " << error << '\n';
        return 1;
    }

    const Time final_target = reference.now + (1ULL << 48);
    std::vector<std::uint64_t> expected = reference.advance(final_target);
    actual.clear();
    wheel.advance_to(final_target);
    if (actual != expected) {
        std::cerr << "final mismatch seed=" << seed << " actual=" << actual.size()
                  << " expected=" << expected.size() << '\n';
        return 1;
    }
    const std::string final_diagnostic = wheel.diagnose();
    if (wheel.active_count() != 0 || !final_diagnostic.empty()) {
        std::cerr << "final residue label seed=" << seed
                  << " active=" << wheel.active_count()
                  << " bindings=" << bindings.size()
                  << " now=" << wheel.now()
                  << " target=" << final_target
                  << " diagnostic=" << final_diagnostic << '\n';
        return 1;
    }
    return 0;
}

int test_basic_exact_timing() {
    tw::TimingWheel<Time> wheel(16, 2);
    std::vector<int> order;

    wheel.schedule_after(1, [&](tw::TimerHandle) { order.push_back(1); });
    wheel.schedule_after(2, [&](tw::TimerHandle) { order.push_back(2); });
    wheel.schedule_after(16, [&](tw::TimerHandle) { order.push_back(3); });
    wheel.schedule_after(17, [&](tw::TimerHandle) { order.push_back(4); });

    wheel.advance_to(15);
    CHECK((order == std::vector<int>{1, 2}));
    wheel.advance_to(16);
    CHECK((order == std::vector<int>{1, 2, 3}));
    wheel.advance_to(17);
    CHECK((order == std::vector<int>{1, 2, 3, 4}));
    CHECK(wheel.active_count() == 0);
    CHECK(wheel.diagnose().empty());
    return 0;
}

int test_same_deadline_fifo_across_cascade() {
    tw::TimingWheel<Time> wheel(4, 4);
    std::vector<int> order;

    wheel.schedule_after(64, [&](tw::TimerHandle) { order.push_back(1); });
    wheel.schedule_after(64, [&](tw::TimerHandle) { order.push_back(3); });

    wheel.advance_to(60);
    wheel.schedule_after(4, [&](tw::TimerHandle) { order.push_back(2); });

    wheel.advance_to(64);
    CHECK((order == std::vector<int>{1, 3, 2}));
    CHECK(wheel.active_count() == 0);
    CHECK(wheel.diagnose().empty());
    return 0;
}

int test_cancel_reschedule_and_self_reschedule() {
    tw::TimingWheel<Time> wheel(16, 2);
    std::vector<int> order;

    tw::TimerHandle canceled = wheel.schedule_after(100, [&](tw::TimerHandle) {
        order.push_back(99);
    });
    tw::TimerHandle moved = wheel.schedule_after(200, [&](tw::TimerHandle) {
        order.push_back(7);
    });
    CHECK(wheel.cancel(canceled));
    CHECK(!wheel.cancel(canceled));
    CHECK(!wheel.cancel(tw::TimerHandle{}));
    CHECK(wheel.reschedule_after(moved, 5));
    CHECK(wheel.reschedule_after(moved, 5, [&](tw::TimerHandle) {
        order.push_back(8);
    }));

    wheel.advance_by(4);
    CHECK(order.empty());
    wheel.advance_by(1);
    CHECK((order == std::vector<int>{8}));
    CHECK(!wheel.reschedule_after(canceled, 1));

    int self_fires = 0;
    tw::TimerHandle self;
        self = wheel.schedule_after(1, [&, self](tw::TimerHandle handle) mutable {
            ++self_fires;
            order.push_back(100 + self_fires);
            if (self_fires < 5) {
                if (!wheel.reschedule_after(handle, 1)) {
                    std::cerr << "self reschedule failed\n";
                    ++g_failures;
                }
            }
        });
    wheel.advance_by(10);
    CHECK(self_fires == 5);
    CHECK((order.size() == 6));
    CHECK(order[0] == 8);
    CHECK(order[1] == 101);
    CHECK(order[5] == 105);
    CHECK(wheel.active_count() == 0);
    CHECK(wheel.diagnose().empty());
    return 0;
}

int test_large_jump_and_64bit_deadline() {
    tw::TimingWheel<Time> wheel(256, 8);
    std::vector<Time> fired;

    const Time far_deadline = 1ULL << 40;
    wheel.schedule_after(far_deadline, [&, far_deadline](tw::TimerHandle) {
        fired.push_back(far_deadline);
    });
    wheel.advance_to(UINT64_MAX);
    CHECK(fired.size() == 1);
    CHECK(fired[0] == far_deadline);
    CHECK(wheel.active_count() == 0);
    CHECK(wheel.diagnose().empty());

    tw::TimingWheel<Time> max_wheel(256, 8);
    int max_fired = 0;
    max_wheel.schedule_after(UINT64_MAX, [&](tw::TimerHandle) { ++max_fired; });
    max_wheel.advance_to(UINT64_MAX);
    CHECK(max_fired == 1);
    CHECK(max_wheel.active_count() == 0);
    CHECK(max_wheel.diagnose().empty());
    return 0;
}

int run_stress() {
    constexpr std::size_t kCount = 1'000'000;
    tw::TimingWheel<Time> wheel(256, 8);
    wheel.reserve_nodes(kCount + 100'000);

    std::mt19937_64 rng(0x123456789abcdefULL);
    std::vector<tw::TimerHandle> handles;
    StressState state;
    state.deadlines.resize(kCount);
    state.seen.assign(kCount, 0);
    state.fired_times.reserve(kCount);
    handles.reserve(kCount);

    for (std::size_t i = 0; i < kCount; ++i) {
        state.deadlines[i] = rng() % (1ULL << 40);
        const std::uint64_t id = static_cast<std::uint64_t>(i);
        handles.push_back(wheel.schedule_after(
            state.deadlines[i], [&state, id](tw::TimerHandle) {
                state.fired_times.push_back(state.deadlines[id]);
                state.seen[id] = 1;
            }));
    }

    for (std::size_t i = 0; i < 100'000; ++i) {
        CHECK(wheel.cancel(handles[i]));
    }
    for (std::size_t i = 100'000; i < 200'000; ++i) {
        state.deadlines[i] = rng() % (1ULL << 40);
        CHECK(wheel.reschedule_after(handles[i], state.deadlines[i]));
    }

    const auto start = std::chrono::steady_clock::now();
    wheel.advance_to(1ULL << 40);
    const auto finish = std::chrono::steady_clock::now();
    const double elapsed_ms =
        std::chrono::duration<double, std::milli>(finish - start).count();

    CHECK(state.fired_times.size() == kCount - 100'000);
    CHECK(wheel.active_count() == 0);
    CHECK(wheel.diagnose().empty());

    for (std::size_t i = 0; i < 100'000; ++i) {
        CHECK(state.seen[i] == 0);
    }
    for (std::size_t i = 100'000; i < kCount; ++i) {
        CHECK(state.seen[i] == 1);
    }
    for (std::size_t i = 1; i < state.fired_times.size(); ++i) {
        CHECK(state.fired_times[i - 1] <= state.fired_times[i]);
    }

    std::cout << "stress: fired=" << state.fired_times.size()
              << " elapsed_ms=" << elapsed_ms
              << " advance_rate=" << static_cast<std::uint64_t>(
                     static_cast<double>(state.fired_times.size()) / elapsed_ms * 1000.0)
              << " events/s\n";
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::string(argv[1]) == "--stress") {
        return run_stress();
    }

    int result = 0;
    result |= test_basic_exact_timing();
    result |= test_same_deadline_fifo_across_cascade();
    result |= test_cancel_reschedule_and_self_reschedule();
    result |= test_large_jump_and_64bit_deadline();
    if (result != 0) {
        return result;
    }

    struct Config {
        const char* name;
        std::size_t slots;
        std::size_t levels;
        Time maximum_delay;
        int seeds;
        int steps;
    };

    const Config configs[] = {
        {"tiny", 4, 3, 1ULL << 20, 10, 260},
        {"small", 8, 4, 1ULL << 28, 8, 320},
        {"medium", 16, 5, 1ULL << 36, 5, 260},
        {"default", 256, 8, 1ULL << 44, 3, 220},
    };

    std::uint64_t seed_base = 0x9e3779b97f4a7c15ULL;
    if (const char* environment_seed = std::getenv("TW_SEED_BASE")) {
        seed_base = std::strtoull(environment_seed, nullptr, 10);
    }
    for (const Config& config : configs) {
        for (int seed_index = 0; seed_index < config.seeds; ++seed_index) {
            const std::uint64_t seed =
                seed_base + static_cast<std::uint64_t>(seed_index) * 0x9e3779b97f4a7c15ULL +
                static_cast<std::uint64_t>(config.slots) * 1000003ULL +
                static_cast<std::uint64_t>(config.levels) * 97ULL;
            std::cout << "fuzz " << config.name << " seed=" << seed << '\n';
            result |= run_fuzz_scenario(seed, config.slots, config.levels,
                                        config.maximum_delay, config.steps);
            if (result != 0) {
                return result;
            }
        }
    }

    std::cout << "all differential tests passed\n";
    return g_failures == 0 ? 0 : 1;
}
