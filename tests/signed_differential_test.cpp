#include "gsb/timing_wheel.hpp"

#include <cstdint>
#include <iostream>
#include <map>
#include <random>
#include <unordered_map>
#include <utility>
#include <vector>

namespace tw = gsb::timing_wheel;
using Time = std::int64_t;
using Handle = tw::TimerHandle;

namespace {

struct ReferenceTask {
    std::uint64_t id;
    std::uint64_t sequence;
    Time deadline;
    bool active;
};

struct Config {
    std::size_t slots;
    std::size_t levels;
    Time maximum_delay;
    int steps;
};

Time random_value(std::mt19937_64& rng, Time maximum) {
    switch (rng() % 12) {
    case 0:
        return 0;
    case 1:
        return 1;
    case 2:
        return static_cast<Time>(rng() % 16);
    case 3:
        return static_cast<Time>(rng() % 256);
    case 4:
        return 16;
    case 5:
        return 256;
    case 6:
        return 4096;
    case 7:
        return static_cast<Time>(1LL << 20);
    default:
        return static_cast<Time>(rng() % static_cast<std::uint64_t>(maximum + 1));
    }
}

int run_config(const Config& config, std::uint64_t seed) {
    std::mt19937_64 rng(seed);
    tw::TimingWheel<Time> wheel(config.slots, config.levels);
    wheel.reserve_nodes(static_cast<std::size_t>(config.steps) * 6 + 128);

    std::map<std::pair<Time, std::uint64_t>, std::uint64_t> pending;
    std::unordered_map<std::uint64_t, ReferenceTask> tasks;
    std::vector<std::pair<std::uint64_t, Handle>> live;
    std::vector<std::uint64_t> actual;

    Time now = 0;
    std::uint64_t next_id = 1;
    std::uint64_t next_sequence = 1;

    auto schedule_reference = [&](Time delay) -> std::uint64_t {
        const std::uint64_t id = next_id++;
        const std::uint64_t sequence = next_sequence++;
        const Time deadline = now + delay;
        tasks.emplace(id, ReferenceTask{id, sequence, deadline, true});
        pending.emplace(std::make_pair(deadline, sequence), id);
        return id;
    };

    auto advance_reference = [&](Time target) {
        std::vector<std::uint64_t> expected;
        while (!pending.empty()) {
            auto first = pending.begin();
            if (first->first.first > target) {
                break;
            }
            const std::uint64_t id = first->second;
            pending.erase(first);
            tasks.at(id).active = false;
            expected.push_back(id);
        }
        now = target;
        return expected;
    };

    for (int step = 0; step < config.steps; ++step) {
        const int mutations = 1 + static_cast<int>(rng() % 4);
        for (int mutation = 0; mutation < mutations; ++mutation) {
            const int operation = live.empty() ? 0 : static_cast<int>(rng() % 10);

            if (operation < 4) {
                const Time delay = random_value(rng, config.maximum_delay);
                const std::uint64_t id = schedule_reference(delay);
                Handle handle = wheel.schedule_after(
                    delay, [id, &actual](Handle) { actual.push_back(id); });
                if (!handle.valid()) {
                    std::cerr << "invalid handle\n";
                    return 1;
                }
                live.emplace_back(id, handle);
            } else if (operation < 7) {
                const std::size_t index = rng() % live.size();
                const auto [id, handle] = live[index];
                if (!wheel.cancel(handle)) {
                    std::cerr << "cancel failed id=" << id << '\n';
                    return 1;
                }
                ReferenceTask& task = tasks.at(id);
                pending.erase(std::make_pair(task.deadline, task.sequence));
                task.active = false;
                live[index] = std::move(live.back());
                live.pop_back();
            } else {
                const std::size_t index = rng() % live.size();
                const std::uint64_t id = live[index].first;
                Handle handle = live[index].second;
                const Time delay = random_value(rng, config.maximum_delay);
                ReferenceTask& task = tasks.at(id);
                pending.erase(std::make_pair(task.deadline, task.sequence));
                task.deadline = now + delay;
                task.sequence = next_sequence++;
                task.active = true;
                pending.emplace(std::make_pair(task.deadline, task.sequence), id);
                if (!wheel.reschedule_after(handle, delay)) {
                    std::cerr << "reschedule failed id=" << id << '\n';
                    return 1;
                }
            }
        }

        const Time jump = random_value(rng, config.maximum_delay / 4);
        const Time target = now + jump;
        std::vector<std::uint64_t> expected = advance_reference(target);
        actual.clear();
        wheel.advance_to(target);

        if (actual != expected) {
            std::cerr << "signed order mismatch slots=" << config.slots
                      << " levels=" << config.levels << " step=" << step
                      << " actual=" << actual.size() << " expected=" << expected.size()
                      << '\n';
            return 1;
        }

        std::vector<std::pair<std::uint64_t, Handle>> remaining;
        remaining.reserve(live.size());
        for (const auto& binding : live) {
            if (tasks.at(binding.first).active) {
                remaining.push_back(binding);
            }
        }
        live.swap(remaining);

        const std::string diagnostic = wheel.diagnose();
        if (!diagnostic.empty() || wheel.active_count() != live.size()) {
            std::cerr << "signed invariant failure: " << diagnostic
                      << " active=" << wheel.active_count()
                      << " live=" << live.size() << '\n';
            return 1;
        }
    }

    const Time final_target = now + static_cast<Time>(1LL << 42);
    std::vector<std::uint64_t> expected = advance_reference(final_target);
    actual.clear();
    wheel.advance_to(final_target);
    if (actual != expected || wheel.active_count() != 0 || !wheel.diagnose().empty()) {
        std::cerr << "signed final failure actual=" << actual.size()
                  << " expected=" << expected.size()
                  << " active=" << wheel.active_count()
                  << " diagnostic=" << wheel.diagnose() << '\n';
        return 1;
    }

    std::cout << "signed fuzz passed slots=" << config.slots
              << " levels=" << config.levels << " seed=" << seed << '\n';
    return 0;
}

}  // namespace

int main() {
    const Config configs[] = {
        {4, 3, static_cast<Time>(1LL << 20), 220},
        {8, 4, static_cast<Time>(1LL << 30), 260},
        {16, 5, static_cast<Time>(1LL << 36), 220},
        {256, 8, static_cast<Time>(1LL << 40), 120},
    };

    std::uint64_t seed = 0x517cc1b727220a95ULL;
    for (const Config& config : configs) {
        if (run_config(config, seed) != 0) {
            return 1;
        }
        seed += 0x9e3779b97f4a7c15ULL;
    }
    std::cout << "all signed differential tests passed\n";
    return 0;
}
