#include "remat/activation_scheduler.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <queue>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace remat {
namespace {

constexpr double kInf = std::numeric_limits<double>::infinity();

struct Bits {
    int n = 0;
    std::vector<std::uint64_t> words;

    Bits() = default;

    explicit Bits(int size) : n(size), words(static_cast<std::size_t>((size + 63) / 64), 0) {}

    bool test(int index) const noexcept {
        return (words[static_cast<std::size_t>(index / 64)] &
                (std::uint64_t{1} << static_cast<unsigned>(index & 63))) != 0;
    }

    void set(int index) noexcept {
        words[static_cast<std::size_t>(index / 64)] |=
            (std::uint64_t{1} << static_cast<unsigned>(index & 63));
    }

    void reset(int index) noexcept {
        words[static_cast<std::size_t>(index / 64)] &=
            ~(std::uint64_t{1} << static_cast<unsigned>(index & 63));
    }

    bool any() const noexcept {
        for (std::uint64_t word : words) {
            if (word != 0) {
                return true;
            }
        }
        return false;
    }

    bool intersects(const Bits& other) const noexcept {
        const std::size_t count = std::min(words.size(), other.words.size());
        for (std::size_t i = 0; i < count; ++i) {
            if ((words[i] & other.words[i]) != 0) {
                return true;
            }
        }
        return false;
    }

    int count() const noexcept {
        int result = 0;
        for (std::uint64_t word : words) {
            while (word != 0) {
                word &= word - 1;
                ++result;
            }
        }
        return result;
    }

    bool operator==(const Bits& other) const noexcept {
        return n == other.n && words == other.words;
    }
};

Bits complement(const Bits& bits) {
    Bits result = bits;
    for (std::uint64_t& word : result.words) {
        word = ~word;
    }
    if (result.n > 0) {
        const int used = result.n & 63;
        if (used != 0) {
            result.words.back() &=
                (std::uint64_t{1} << static_cast<unsigned>(used)) - 1;
        }
    }
    return result;
}

struct StateKey {
    Bits done;
    Bits live;

    bool operator==(const StateKey& other) const noexcept {
        return done == other.done && live == other.live;
    }
};

struct StateKeyHash {
    std::size_t operator()(const StateKey& key) const noexcept {
        std::size_t seed = 0x9e3779b97f4a7c15ULL;
        for (std::uint64_t word : key.done.words) {
            seed ^= static_cast<std::size_t>(word) + 0x9e3779b97f4a7c15ULL +
                    (seed << 6U) + (seed >> 2U);
        }
        for (std::uint64_t word : key.live.words) {
            seed ^= static_cast<std::size_t>(word) + 0x517cc1b727220a95ULL +
                    (seed << 6U) + (seed >> 2U);
        }
        return seed;
    }
};

StateKey make_key(const Bits& done, const Bits& live) {
    return StateKey{done, live};
}

struct PreparedGraph {
    bool valid = true;
    std::string error;
    int n = 0;
    std::vector<std::vector<int>> deps;
    std::vector<std::vector<int>> consumers;
    std::vector<std::uint64_t> mem;
    std::vector<double> flops;
    std::vector<char> external;
    std::vector<char> pinned;
    std::vector<Bits> descendants;
    std::vector<int> topo_order;
    std::uint64_t initial_memory = 0;
    int required_count = 0;

    Bits initial_done() const {
        Bits result(n);
        for (int i = 0; i < n; ++i) {
            if (external[i]) {
                result.set(i);
            }
        }
        return result;
    }

    Bits initial_live() const {
        return initial_done();
    }
};

bool parse_prepared(const Graph& graph, PreparedGraph& prepared, std::string& error) {
    prepared = PreparedGraph{};
    prepared.n = static_cast<int>(graph.nodes.size());
    if (prepared.n < 0 || graph.nodes.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        error = "graph has too many nodes";
        prepared.valid = false;
        return false;
    }
    prepared.deps.resize(static_cast<std::size_t>(prepared.n));
    prepared.consumers.resize(static_cast<std::size_t>(prepared.n));
    prepared.mem.resize(static_cast<std::size_t>(prepared.n));
    prepared.flops.resize(static_cast<std::size_t>(prepared.n));
    prepared.external.resize(static_cast<std::size_t>(prepared.n), 0);
    prepared.pinned.resize(static_cast<std::size_t>(prepared.n), 0);

    for (int v = 0; v < prepared.n; ++v) {
        const Node& node = graph.nodes[static_cast<std::size_t>(v)];
        if (!std::isfinite(node.flops) || node.flops < 0.0) {
            error = "node " + std::to_string(v) + " has an invalid flops value";
            return false;
        }
        prepared.mem[static_cast<std::size_t>(v)] = node.mem;
        prepared.flops[static_cast<std::size_t>(v)] = node.flops;
        prepared.external[static_cast<std::size_t>(v)] = node.initial_resident ? 1 : 0;
        prepared.pinned[static_cast<std::size_t>(v)] =
            static_cast<char>(node.initial_resident || node.pinned);
        if (!node.initial_resident) {
            ++prepared.required_count;
        } else {
            if (prepared.initial_memory > std::numeric_limits<std::uint64_t>::max() - node.mem) {
                error = "initial resident memory overflows uint64";
                return false;
            }
            prepared.initial_memory += node.mem;
        }

        std::vector<int> deps = node.deps;
        std::sort(deps.begin(), deps.end());
        deps.erase(std::unique(deps.begin(), deps.end()), deps.end());
        for (int dep : deps) {
            if (dep < 0 || dep >= prepared.n) {
                error = "node " + std::to_string(v) + " has an out-of-range dependency";
                return false;
            }
            if (dep == v) {
                error = "node " + std::to_string(v) + " depends on itself";
                return false;
            }
        }
        prepared.deps[static_cast<std::size_t>(v)] = std::move(deps);
    }

    for (int v = 0; v < prepared.n; ++v) {
        for (int dep : prepared.deps[static_cast<std::size_t>(v)]) {
            prepared.consumers[static_cast<std::size_t>(dep)].push_back(v);
        }
    }

    std::vector<int> indegree(static_cast<std::size_t>(prepared.n), 0);
    for (int v = 0; v < prepared.n; ++v) {
        indegree[static_cast<std::size_t>(v)] =
            static_cast<int>(prepared.deps[static_cast<std::size_t>(v)].size());
    }
    std::priority_queue<int, std::vector<int>, std::greater<int>> ready;
    for (int v = 0; v < prepared.n; ++v) {
        if (indegree[static_cast<std::size_t>(v)] == 0) {
            ready.push(v);
        }
    }
    while (!ready.empty()) {
        const int v = ready.top();
        ready.pop();
        prepared.topo_order.push_back(v);
        for (int consumer : prepared.consumers[static_cast<std::size_t>(v)]) {
            if (--indegree[static_cast<std::size_t>(consumer)] == 0) {
                ready.push(consumer);
            }
        }
    }
    if (static_cast<int>(prepared.topo_order.size()) != prepared.n) {
        error = "graph contains a cycle";
        return false;
    }

    prepared.descendants.resize(static_cast<std::size_t>(prepared.n));
    for (int index = prepared.n - 1; index >= 0; --index) {
        const int v = prepared.topo_order[static_cast<std::size_t>(index)];
        Bits descendants(prepared.n);
        for (int consumer : prepared.consumers[static_cast<std::size_t>(v)]) {
            descendants.set(consumer);
            const Bits& child = prepared.descendants[static_cast<std::size_t>(consumer)];
            for (std::size_t word = 0; word < descendants.words.size(); ++word) {
                descendants.words[word] |= child.words[word];
            }
        }
        prepared.descendants[static_cast<std::size_t>(v)] = std::move(descendants);
    }

    return true;
}

bool fits_capacity(std::uint64_t resident, std::uint64_t output, std::uint64_t budget) {
    return resident <= budget && output <= budget - resident;
}

struct SearchState {
    Bits done;
    Bits live;
    std::uint64_t mem = 0;
    double extra_flops = 0.0;
    int parent = -1;
    Command command;
    int done_count = 0;
};

struct Arena {
    std::vector<SearchState> states;

    int add(Bits done,
            Bits live,
            std::uint64_t mem,
            double extra_flops,
            int parent,
            Command command,
            int done_count) {
        SearchState state;
        state.done = std::move(done);
        state.live = std::move(live);
        state.mem = mem;
        state.extra_flops = extra_flops;
        state.parent = parent;
        state.command = command;
        state.done_count = done_count;
        states.push_back(std::move(state));
        return static_cast<int>(states.size() - 1);
    }
};

double heuristic_lower_bound(const PreparedGraph& graph,
                             const Bits& done,
                             const Bits& live,
                             const Bits& not_done) {
    double best = 0.0;
    std::vector<char> seen(static_cast<std::size_t>(graph.n), 0);
    std::vector<int> stack;
    for (int target = 0; target < graph.n; ++target) {
        if (!not_done.test(target)) {
            continue;
        }
        std::fill(seen.begin(), seen.end(), 0);
        while (!stack.empty()) {
            stack.pop_back();
        }
        for (int dep : graph.deps[static_cast<std::size_t>(target)]) {
            stack.push_back(dep);
        }
        double cost = 0.0;
        while (!stack.empty()) {
            const int v = stack.back();
            stack.pop_back();
            if (seen[static_cast<std::size_t>(v)] || live.test(v)) {
                continue;
            }
            seen[static_cast<std::size_t>(v)] = 1;
            if (done.test(v)) {
                cost += graph.flops[static_cast<std::size_t>(v)];
            }
            for (int dep : graph.deps[static_cast<std::size_t>(v)]) {
                stack.push_back(dep);
            }
        }
        if (cost > best) {
            best = cost;
        }
    }
    return best;
}

std::vector<Command> reconstruct(const Arena& arena, int state_id) {
    std::vector<Command> commands;
    while (state_id >= 0 && arena.states[static_cast<std::size_t>(state_id)].parent >= 0) {
        const SearchState& state = arena.states[static_cast<std::size_t>(state_id)];
        commands.push_back(state.command);
        state_id = state.parent;
    }
    std::reverse(commands.begin(), commands.end());
    return commands;
}

struct BeamResult {
    bool found = false;
    double extra_flops = kInf;
    std::vector<Command> commands;
    std::size_t expanded = 0;
};

BeamResult beam_search(const PreparedGraph& graph,
                       std::uint64_t budget,
                       const PlanOptions& options,
                       std::size_t& state_budget) {
    BeamResult result;
    if (state_budget == 0) {
        return result;
    }

    Arena arena;
    const int start = arena.add(graph.initial_done(),
                                graph.initial_live(),
                                graph.initial_memory,
                                0.0,
                                -1,
                                Command{},
                                graph.initial_done().count());
    std::vector<int> beam{start};
    std::unordered_map<StateKey, double, StateKeyHash> best_cost;
    best_cost.emplace(make_key(arena.states[static_cast<std::size_t>(start)].done,
                               arena.states[static_cast<std::size_t>(start)].live),
                      0.0);

    const std::size_t default_steps =
        std::max<std::size_t>(64, static_cast<std::size_t>(graph.n) * 8 + 32);
    const std::size_t max_steps = options.max_steps == 0 ? default_steps : options.max_steps;
    const std::size_t width = std::max<std::size_t>(1, options.beam_width);

    for (std::size_t depth = 0; depth < max_steps && !beam.empty(); ++depth) {
        std::unordered_map<StateKey, int, StateKeyHash> next_ids;

        for (int beam_id : beam) {
            if (state_budget == 0) {
                break;
            }
            const SearchState current = arena.states[static_cast<std::size_t>(beam_id)];
            ++result.expanded;
            --state_budget;

            if (current.done_count == graph.n) {
                if (current.extra_flops < result.extra_flops) {
                    result.found = true;
                    result.extra_flops = current.extra_flops;
                    result.commands = reconstruct(arena, beam_id);
                }
                continue;
            }

            const Bits not_done = complement(current.done);
            bool blocked_ready = false;
            std::vector<int> blocked_targets;

            for (int v = 0; v < graph.n; ++v) {
                if (graph.external[static_cast<std::size_t>(v)] || current.live.test(v)) {
                    continue;
                }
                if (current.done.test(v) &&
                    !graph.descendants[static_cast<std::size_t>(v)].intersects(not_done)) {
                    continue;
                }
                bool deps_live = true;
                for (int dep : graph.deps[static_cast<std::size_t>(v)]) {
                    if (!current.live.test(dep)) {
                        deps_live = false;
                        break;
                    }
                }
                if (!deps_live) {
                    continue;
                }

                const std::uint64_t output_mem = graph.mem[static_cast<std::size_t>(v)];
                if (!fits_capacity(current.mem, output_mem, budget)) {
                    blocked_ready = true;
                    blocked_targets.push_back(v);
                    continue;
                }

                const bool already_done = current.done.test(v);
                Bits next_done = current.done;
                Bits next_live = current.live;
                next_live.set(v);
                if (!already_done) {
                    next_done.set(v);
                }
                const double next_extra =
                    current.extra_flops +
                    (already_done ? graph.flops[static_cast<std::size_t>(v)] : 0.0);
                const Command command{already_done ? CommandKind::Recompute
                                                  : CommandKind::Compute,
                                      v};
                const int child = arena.add(std::move(next_done),
                                            std::move(next_live),
                                            current.mem + output_mem,
                                            next_extra,
                                            beam_id,
                                            command,
                                            current.done_count + (already_done ? 0 : 1));
                const StateKey key = make_key(arena.states[static_cast<std::size_t>(child)].done,
                                              arena.states[static_cast<std::size_t>(child)].live);
                auto global = best_cost.find(key);
                if (global != best_cost.end() && global->second <= next_extra) {
                    continue;
                }
                best_cost[key] = next_extra;
                auto local = next_ids.find(key);
                if (local == next_ids.end() || next_extra < arena.states[static_cast<std::size_t>(local->second)].extra_flops) {
                    next_ids[key] = child;
                }
            }

            if (blocked_ready) {
                for (int target : blocked_targets) {
                    for (int u = 0; u < graph.n; ++u) {
                        if (!current.live.test(u) || graph.pinned[static_cast<std::size_t>(u)] ||
                            graph.mem[static_cast<std::size_t>(u)] == 0) {
                            continue;
                        }
                        bool required_by_target = false;
                        for (int dep : graph.deps[static_cast<std::size_t>(target)]) {
                            if (dep == u) {
                                required_by_target = true;
                                break;
                            }
                        }
                        if (required_by_target) {
                            continue;
                        }

                        Bits next_live = current.live;
                        next_live.reset(u);
                        const StateKey key = make_key(current.done, next_live);
                        auto global = best_cost.find(key);
                        if (global != best_cost.end() && global->second <= current.extra_flops) {
                            continue;
                        }
                        const int child = arena.add(current.done,
                                                    std::move(next_live),
                                                    current.mem - graph.mem[static_cast<std::size_t>(u)],
                                                    current.extra_flops,
                                                    beam_id,
                                                    Command{CommandKind::Evict, u},
                                                    current.done_count);
                        best_cost[key] = current.extra_flops;
                        auto local = next_ids.find(key);
                        if (local == next_ids.end() ||
                            current.extra_flops < arena.states[static_cast<std::size_t>(local->second)].extra_flops) {
                            next_ids[key] = child;
                        }
                    }
                }
            }
        }

        if (next_ids.empty()) {
            break;
        }

        struct Ranked {
            int id;
            double estimate;
            int done_count;
            std::uint64_t mem;
        };
        std::vector<Ranked> ranked;
        ranked.reserve(next_ids.size());
        for (const auto& entry : next_ids) {
            const SearchState& state = arena.states[static_cast<std::size_t>(entry.second)];
            const Bits not_done = complement(state.done);
            const double estimate =
                state.extra_flops + heuristic_lower_bound(graph, state.done, state.live, not_done);
            ranked.push_back(Ranked{entry.second, estimate, state.done_count, state.mem});
        }
        std::sort(ranked.begin(), ranked.end(), [](const Ranked& lhs, const Ranked& rhs) {
            if (lhs.estimate != rhs.estimate) {
                return lhs.estimate < rhs.estimate;
            }
            if (lhs.done_count != rhs.done_count) {
                return lhs.done_count > rhs.done_count;
            }
            return lhs.mem < rhs.mem;
        });
        if (ranked.size() > width) {
            ranked.resize(width);
        }
        beam.clear();
        beam.reserve(ranked.size());
        for (const Ranked& item : ranked) {
            beam.push_back(item.id);
        }
    }

    return result;
}

struct ExactResult {
    bool has_plan = false;
    bool proven_optimal = false;
    bool exhausted = false;
    bool hit_limit = false;
    double extra_flops = kInf;
    std::vector<Command> commands;
    std::size_t expanded = 0;
    std::size_t states_created = 0;
};

ExactResult exact_search(const PreparedGraph& graph,
                         std::uint64_t budget,
                         const PlanOptions& options,
                         double incumbent_cost,
                         std::size_t& state_budget) {
    ExactResult result;
    if (state_budget == 0) {
        result.hit_limit = true;
        return result;
    }

    struct QueueItem {
        double estimate;
        double extra_flops;
        int id;
    };
    struct QueueCompare {
        bool operator()(const QueueItem& lhs, const QueueItem& rhs) const noexcept {
            if (lhs.estimate != rhs.estimate) {
                return lhs.estimate > rhs.estimate;
            }
            if (lhs.extra_flops != rhs.extra_flops) {
                return lhs.extra_flops > rhs.extra_flops;
            }
            return lhs.id > rhs.id;
        }
    };

    Arena arena;
    const Bits initial_done = graph.initial_done();
    const int start = arena.add(initial_done,
                                graph.initial_live(),
                                graph.initial_memory,
                                0.0,
                                -1,
                                Command{},
                                initial_done.count());
    ++result.states_created;
    std::unordered_map<StateKey, double, StateKeyHash> best_cost;
    const StateKey start_key =
        make_key(arena.states[static_cast<std::size_t>(start)].done,
                 arena.states[static_cast<std::size_t>(start)].live);
    best_cost.emplace(start_key, 0.0);
    std::priority_queue<QueueItem, std::vector<QueueItem>, QueueCompare> open;
    {
        const Bits not_done = complement(initial_done);
        const double h = heuristic_lower_bound(graph, initial_done, graph.initial_live(), not_done);
        open.push(QueueItem{h, 0.0, start});
    }

    while (!open.empty()) {
        if (state_budget == 0) {
            result.hit_limit = true;
            break;
        }
        const QueueItem item = open.top();
        open.pop();
        if (std::isfinite(incumbent_cost) && item.estimate >= incumbent_cost) {
            continue;
        }
        const SearchState current = arena.states[static_cast<std::size_t>(item.id)];
        const StateKey key = make_key(current.done, current.live);
        const auto global = best_cost.find(key);
        if (global != best_cost.end() && item.extra_flops > global->second) {
            continue;
        }
        ++result.expanded;
        --state_budget;

        if (current.done_count == graph.n) {
            result.has_plan = true;
            result.proven_optimal = true;
            result.extra_flops = current.extra_flops;
            result.commands = reconstruct(arena, item.id);
            break;
        }

        const Bits not_done = complement(current.done);
        bool blocked_ready = false;
        std::vector<int> blocked_targets;

        for (int v = 0; v < graph.n; ++v) {
            if (graph.external[static_cast<std::size_t>(v)] || current.live.test(v)) {
                continue;
            }
            if (current.done.test(v) &&
                !graph.descendants[static_cast<std::size_t>(v)].intersects(not_done)) {
                continue;
            }
            bool deps_live = true;
            for (int dep : graph.deps[static_cast<std::size_t>(v)]) {
                if (!current.live.test(dep)) {
                    deps_live = false;
                    break;
                }
            }
            if (!deps_live) {
                continue;
            }
            const std::uint64_t output_mem = graph.mem[static_cast<std::size_t>(v)];
            if (!fits_capacity(current.mem, output_mem, budget)) {
                blocked_ready = true;
                blocked_targets.push_back(v);
                continue;
            }
            const bool already_done = current.done.test(v);
            Bits next_done = current.done;
            Bits next_live = current.live;
            next_live.set(v);
            if (!already_done) {
                next_done.set(v);
            }
            const double next_extra =
                current.extra_flops +
                (already_done ? graph.flops[static_cast<std::size_t>(v)] : 0.0);
            const int child = arena.add(std::move(next_done),
                                        std::move(next_live),
                                        current.mem + output_mem,
                                        next_extra,
                                        item.id,
                                        Command{already_done ? CommandKind::Recompute
                                                             : CommandKind::Compute,
                                                v},
                                        current.done_count + (already_done ? 0 : 1));
            ++result.states_created;
            const StateKey child_key =
                make_key(arena.states[static_cast<std::size_t>(child)].done,
                         arena.states[static_cast<std::size_t>(child)].live);
            auto found = best_cost.find(child_key);
            if (found != best_cost.end() && found->second <= next_extra) {
                continue;
            }
            best_cost[child_key] = next_extra;
            const Bits child_not_done = complement(arena.states[static_cast<std::size_t>(child)].done);
            const double h = heuristic_lower_bound(graph,
                                                   arena.states[static_cast<std::size_t>(child)].done,
                                                   arena.states[static_cast<std::size_t>(child)].live,
                                                   child_not_done);
            open.push(QueueItem{next_extra + h, next_extra, child});
        }

        if (blocked_ready) {
            for (int target : blocked_targets) {
                for (int u = 0; u < graph.n; ++u) {
                    if (!current.live.test(u) || graph.pinned[static_cast<std::size_t>(u)] ||
                        graph.mem[static_cast<std::size_t>(u)] == 0) {
                        continue;
                    }
                    bool required_by_target = false;
                    for (int dep : graph.deps[static_cast<std::size_t>(target)]) {
                        if (dep == u) {
                            required_by_target = true;
                            break;
                        }
                    }
                    if (required_by_target) {
                        continue;
                    }
                    Bits next_live = current.live;
                    next_live.reset(u);
                    const StateKey child_key = make_key(current.done, next_live);
                    auto found = best_cost.find(child_key);
                    if (found != best_cost.end() && found->second <= current.extra_flops) {
                        continue;
                    }
                    const int child = arena.add(current.done,
                                                std::move(next_live),
                                                current.mem - graph.mem[static_cast<std::size_t>(u)],
                                                current.extra_flops,
                                                item.id,
                                                Command{CommandKind::Evict, u},
                                                current.done_count);
                    ++result.states_created;
                    best_cost[child_key] = current.extra_flops;
                    const Bits child_not_done = complement(current.done);
                    const double h = heuristic_lower_bound(graph,
                                                           arena.states[static_cast<std::size_t>(child)].done,
                                                           arena.states[static_cast<std::size_t>(child)].live,
                                                           child_not_done);
                    open.push(QueueItem{current.extra_flops + h, current.extra_flops, child});
                }
            }
        }
    }

    if (!result.has_plan && !result.hit_limit) {
        result.exhausted = true;
        if (std::isfinite(incumbent_cost)) {
            result.proven_optimal = true;
        }
    }
    return result;
}

Plan build_plan(const Graph& graph,
                std::uint64_t budget,
                const std::vector<Command>& commands,
                PlanStatus status,
                std::size_t expanded,
                std::string message) {
    Plan result;
    result.status = status;
    result.commands = commands;
    result.expanded_states = expanded;
    result.message = std::move(message);

    const SimulationResult simulation = simulate(graph, budget, result.commands);
    if (!simulation.valid) {
        result.status = PlanStatus::InvalidInput;
        result.message = "internal plan verification failed: " + simulation.error;
        return result;
    }
    result.peak_memory = simulation.peak_memory;
    result.final_resident_memory = simulation.final_resident_memory;
    result.recompute_flops = simulation.recompute_flops;
    result.total_flops = simulation.total_flops;
    return result;
}

}  // namespace

const char* to_string(CommandKind kind) noexcept {
    switch (kind) {
    case CommandKind::Compute:
        return "Compute";
    case CommandKind::Evict:
        return "Evict";
    case CommandKind::Recompute:
        return "Recompute";
    }
    return "Unknown";
}

const char* to_string(NodeKind kind) noexcept {
    switch (kind) {
    case NodeKind::Forward:
        return "Forward";
    case NodeKind::Backward:
        return "Backward";
    case NodeKind::Auxiliary:
        return "Auxiliary";
    }
    return "Unknown";
}

const char* to_string(PlanStatus status) noexcept {
    switch (status) {
    case PlanStatus::Optimal:
        return "Optimal";
    case PlanStatus::Feasible:
        return "Feasible";
    case PlanStatus::Infeasible:
        return "Infeasible";
    case PlanStatus::InvalidInput:
        return "InvalidInput";
    case PlanStatus::SearchLimit:
        return "SearchLimit";
    }
    return "Unknown";
}

int Graph::add_node(std::string name,
                    std::vector<int> deps,
                    std::uint64_t mem,
                    double flops,
                    NodeKind kind) {
    Node node;
    node.name = std::move(name);
    node.deps = std::move(deps);
    node.mem = mem;
    node.flops = flops;
    node.kind = kind;
    nodes.push_back(std::move(node));
    return static_cast<int>(nodes.size() - 1);
}

const Node& Graph::operator[](int node) const {
    return nodes[static_cast<std::size_t>(node)];
}

Node& Graph::operator[](int node) {
    return nodes[static_cast<std::size_t>(node)];
}

std::size_t Graph::size() const noexcept {
    return nodes.size();
}

bool Plan::ok() const noexcept {
    return status == PlanStatus::Optimal || status == PlanStatus::Feasible;
}

bool Plan::feasible() const noexcept {
    return ok();
}

SimulationResult simulate(const Graph& graph,
                          std::uint64_t max_memory,
                          const std::vector<Command>& commands,
                          SimulationOptions options) {
    SimulationResult result;
    const std::size_t n = graph.nodes.size();
    if (n > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        result.error = "graph has too many nodes";
        return result;
    }

    std::vector<char> live(n, 0);
    std::vector<char> done(n, 0);
    std::vector<char> external(n, 0);
    std::vector<char> pinned(n, 0);
    std::uint64_t resident = 0;
    for (std::size_t v = 0; v < n; ++v) {
        const Node& node = graph.nodes[v];
        if (!std::isfinite(node.flops) || node.flops < 0.0) {
            result.error = "node " + std::to_string(v) + " has an invalid flops value";
            return result;
        }
        external[v] = node.initial_resident ? 1 : 0;
        pinned[v] = static_cast<char>(node.initial_resident || node.pinned);
        if (node.initial_resident) {
            if (node.mem > max_memory || resident > max_memory - node.mem) {
                result.error = "initial resident tensors exceed the memory budget";
                return result;
            }
            resident += node.mem;
            live[v] = 1;
            done[v] = 1;
        }
    }
    result.peak_memory = resident;

    for (std::size_t index = 0; index < commands.size(); ++index) {
        const Command& command = commands[index];
        if (command.node < 0 || static_cast<std::size_t>(command.node) >= n) {
            result.error = "command " + std::to_string(index) + " references an invalid node";
            return result;
        }
        const int v = command.node;
        const std::size_t u = static_cast<std::size_t>(v);
        const Node& node = graph.nodes[u];

        switch (command.kind) {
        case CommandKind::Compute:
        case CommandKind::Recompute: {
            if (done[u] && options.require_canonical_commands &&
                command.kind == CommandKind::Compute) {
                result.error = "command " + std::to_string(index) +
                               " uses Compute for an already computed node";
                return result;
            }
            if (!done[u] && options.require_canonical_commands &&
                command.kind == CommandKind::Recompute) {
                result.error = "command " + std::to_string(index) +
                               " uses Recompute for a node that has never been computed";
                return result;
            }
            if (live[u]) {
                result.error = "command " + std::to_string(index) +
                               " computes a node whose output is already live";
                return result;
            }
            if (node.mem > max_memory || resident > max_memory - node.mem) {
                result.error = "command " + std::to_string(index) +
                               " exceeds the memory budget";
                return result;
            }
            for (int dep : node.deps) {
                if (dep < 0 || static_cast<std::size_t>(dep) >= n) {
                    result.error = "node " + std::to_string(v) +
                                   " has an out-of-range dependency";
                    return result;
                }
                if (!live[static_cast<std::size_t>(dep)]) {
                    result.error = "command " + std::to_string(index) + " (node " +
                                   std::to_string(v) + ") is missing live dependency " +
                                   std::to_string(dep);
                    return result;
                }
            }
            resident += node.mem;
            live[u] = 1;
            done[u] = 1;
            result.total_flops += node.flops;
            if (command.kind == CommandKind::Recompute) {
                result.recompute_flops += node.flops;
                ++result.recompute_count;
            }
            if (resident > result.peak_memory) {
                result.peak_memory = resident;
            }
            break;
        }
        case CommandKind::Evict:
            if (!live[u]) {
                result.error = "command " + std::to_string(index) +
                               " evicts a node whose output is not live";
                return result;
            }
            if (pinned[u]) {
                result.error = "command " + std::to_string(index) +
                               " evicts a pinned or initially resident tensor";
                return result;
            }
            live[u] = 0;
            resident -= node.mem;
            break;
        }
        result.resident_after.push_back(resident);
    }

    if (options.require_complete) {
        for (std::size_t v = 0; v < n; ++v) {
            if (done[v]) {
                continue;
            } else {
                result.error = "node " + std::to_string(v) + " was never computed";
                return result;
            }
        }
    }

    result.final_resident_memory = resident;
    result.valid = true;
    return result;
}

bool verify_plan(const Graph& graph,
                 std::uint64_t max_memory,
                 const Plan& plan,
                 std::string* error) {
    if (!plan.ok()) {
        if (error != nullptr) {
            *error = "plan status is " + std::string(to_string(plan.status));
        }
        return false;
    }
    const SimulationResult simulation = simulate(graph, max_memory, plan.commands);
    if (!simulation.valid) {
        if (error != nullptr) {
            *error = simulation.error;
        }
        return false;
    }
    if (simulation.peak_memory != plan.peak_memory ||
        simulation.recompute_flops != plan.recompute_flops ||
        simulation.total_flops != plan.total_flops) {
        if (error != nullptr) {
            *error = "plan accounting does not match simulated execution";
        }
        return false;
    }
    return true;
}

Plan plan(const Graph& graph,
          std::uint64_t max_memory,
          PlanOptions options) {
    PreparedGraph prepared;
    std::string error;
    if (!parse_prepared(graph, prepared, error)) {
        Plan result;
        result.status = PlanStatus::InvalidInput;
        result.message = std::move(error);
        return result;
    }

    if (prepared.initial_memory > max_memory) {
        Plan result;
        result.status = PlanStatus::Infeasible;
        result.message = "initially resident tensors exceed the memory budget";
        return result;
    }
    if (prepared.n == 0) {
        return build_plan(graph, max_memory, {}, PlanStatus::Optimal, 0, "empty graph");
    }

    for (int v = 0; v < prepared.n; ++v) {
        if (prepared.external[static_cast<std::size_t>(v)]) {
            continue;
        }
        std::uint64_t footprint = prepared.mem[static_cast<std::size_t>(v)];
        Bits counted(prepared.n);
        for (int u = 0; u < prepared.n; ++u) {
            if (prepared.external[static_cast<std::size_t>(u)]) {
                counted.set(u);
            }
        }
        for (int dep : prepared.deps[static_cast<std::size_t>(v)]) {
            counted.set(dep);
        }
        for (std::uint64_t u = 0; u < static_cast<std::uint64_t>(prepared.n); ++u) {
            if (counted.test(static_cast<int>(u))) {
                const std::uint64_t amount = prepared.mem[static_cast<std::size_t>(u)];
                if (footprint > max_memory || amount > max_memory - footprint) {
                    Plan result;
                    result.status = PlanStatus::Infeasible;
                    result.message = "node " + std::to_string(v) +
                                     " requires more than the memory budget at its launch";
                    return result;
                }
                footprint += amount;
            }
        }
    }

    std::size_t state_budget = std::max<std::size_t>(1, options.max_search_states);
    BeamResult beam = beam_search(prepared, max_memory, options, state_budget);
    std::size_t expanded = beam.expanded;

    if (beam.found && beam.extra_flops <= 0.0) {
        return build_plan(graph, max_memory, beam.commands, PlanStatus::Optimal, expanded,
                          "zero-recompute schedule");
    }

    if (options.try_exact && prepared.n <= static_cast<int>(options.exact_node_limit) &&
        state_budget > 0) {
        ExactResult exact = exact_search(prepared,
                                         max_memory,
                                         options,
                                         beam.found ? beam.extra_flops : kInf,
                                         state_budget);
        expanded += exact.expanded;
        if (exact.has_plan) {
            return build_plan(graph,
                              max_memory,
                              exact.commands,
                              exact.proven_optimal ? PlanStatus::Optimal : PlanStatus::Feasible,
                              expanded,
                              exact.proven_optimal ? "exact search proved optimality"
                                                   : "exact search found a feasible plan");
        }
        if (exact.exhausted) {
            if (beam.found) {
                return build_plan(graph, max_memory, beam.commands, PlanStatus::Optimal, expanded,
                                  "exact search exhausted cheaper states; beam schedule is optimal");
            }
            Plan result;
            result.status = PlanStatus::Infeasible;
            result.expanded_states = expanded;
            result.message = "reachable state space exhausted without a valid schedule";
            return result;
        }
        if (exact.hit_limit) {
            if (beam.found) {
                return build_plan(graph, max_memory, beam.commands, PlanStatus::Feasible, expanded,
                                  "search limit reached; returning best feasible schedule");
            }
            Plan result;
            result.status = PlanStatus::SearchLimit;
            result.expanded_states = expanded;
            result.message = "search limit reached before feasibility could be decided";
            return result;
        }
    }

    if (beam.found) {
        return build_plan(graph, max_memory, beam.commands, PlanStatus::Feasible, expanded,
                          "beam search found a feasible schedule");
    }

    Plan result;
    result.status = PlanStatus::SearchLimit;
    result.expanded_states = expanded;
    result.message = "heuristic search did not find a schedule; exhaustive proof was not run";
    return result;
}

Plan schedule(const Graph& graph,
              std::uint64_t max_memory,
              PlanOptions options) {
    return plan(graph, max_memory, std::move(options));
}

namespace planner {

Plan plan(const Graph& graph,
          std::uint64_t max_memory,
          PlanOptions options) {
    return remat::plan(graph, max_memory, std::move(options));
}

}  // namespace planner

}  // namespace remat
