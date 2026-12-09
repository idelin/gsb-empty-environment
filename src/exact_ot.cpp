#include "exact_ot.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <limits>
#include <new>
#include <utility>
#include <vector>

namespace exact_ot {
namespace {

constexpr double kScalingFactor = 1.0 / 16.0;
constexpr double kMassRelativeTolerance = 1e-12;
constexpr double kMassAbsoluteTolerance = 1e-13;
constexpr double kInputBalanceTolerance = 1e-12;
constexpr double kCycleTolerance = 1e-16;
constexpr double kTieBreakAmplitude = 1e-12;
constexpr double kFinalEpsilon = 1.0 / 4294967296.0;

}  // namespace

struct ExactTransportSolver::Impl {
    Capacity cap{};

    std::uint32_t source_count = 0;
    std::uint32_t target_count = 0;
    std::uint32_t node_count = 0;
    std::size_t edge_count = 0;
    double supply_normalizer = 1.0;
    double demand_normalizer = 1.0;
    bool refine_stalled = false;

    std::vector<std::uint32_t> head;
    std::vector<std::uint32_t> adjacency;
    std::vector<std::uint32_t> outgoing_begin;
    std::vector<std::uint32_t> current;
    std::vector<std::uint32_t> active_queue;
    std::vector<std::uint32_t> predecessor;
    std::vector<std::uint32_t> relax_count;
    std::vector<std::uint32_t> cycle_arcs;
    std::vector<std::uint8_t> active;
    std::vector<std::uint8_t> in_queue;
    std::vector<std::uint8_t> certificate_mask;
    std::vector<std::uint32_t> certificate_indices;

    std::vector<double> arc_cost;
    std::vector<double> true_cost;
    std::vector<double> residual;
    std::vector<double> excess;
    std::vector<double> potential;
    std::vector<double> edge_flow;
    std::vector<double> distance;
    std::vector<double> mass_tolerance;

    Result result{};

    void allocate(const Capacity& capacity) {
        if (capacity.max_edges > std::numeric_limits<std::size_t>::max() / 2) {
            throw std::bad_alloc();
        }
        const std::size_t nodes =
            static_cast<std::size_t>(capacity.max_sources) +
            static_cast<std::size_t>(capacity.max_targets);
        const std::size_t arcs = capacity.max_edges * 2;

        head.resize(arcs);
        adjacency.resize(arcs);
        arc_cost.resize(arcs);
        true_cost.resize(arcs);
        residual.resize(arcs);
        outgoing_begin.resize(nodes + 1);
        current.resize(nodes + 1);
        active_queue.resize(nodes + 1);
        predecessor.resize(nodes + 1);
        relax_count.resize(nodes + 1);
        cycle_arcs.resize(nodes + 1);
        active.resize(nodes + 1);
        in_queue.resize(nodes + 1);
        excess.resize(nodes + 1);
        potential.resize(nodes + 1);
        distance.resize(nodes + 1);
        mass_tolerance.resize(nodes + 1);
        edge_flow.resize(capacity.max_edges);
        certificate_mask.resize(capacity.max_sources);
        certificate_indices.resize(capacity.max_sources);
        cap = capacity;
    }

    Result solve(const ProblemView& problem, const SolutionView* output);
    Result validate_and_build(const ProblemView& problem);
    bool find_feasible_flow(const ProblemView& problem);
    double send_feasible_path(std::uint32_t source,
                              std::uint32_t sink_level);
    bool repair_imbalance(const ProblemView& problem);
    double send_repair_path(std::uint32_t source, std::uint32_t sink_level);
    bool refine(double epsilon, std::size_t& relabel_count);
    bool optimize_and_certify(std::size_t& cycle_count);
    bool balance_positive_support(const ProblemView& problem);
    bool push(std::uint32_t arc, double amount);
    Result finish(const ProblemView& problem, double total_mass, double cost_scale,
                  std::size_t rounds, std::size_t relabels);
    void fill_external(const SolutionView& output);
    void clear_certificate();
};

Result ExactTransportSolver::Impl::validate_and_build(const ProblemView& problem) {
    result = Result{};
    clear_certificate();

    if ((problem.source_count != 0 && problem.supply == nullptr) ||
        (problem.target_count != 0 && problem.demand == nullptr) ||
        (problem.edge_count != 0 && problem.edges == nullptr)) {
        result.status = Status::non_finite_input;
        return result;
    }
    if (problem.source_count > cap.max_sources || problem.target_count > cap.max_targets ||
        problem.edge_count > cap.max_edges) {
        result.status = Status::insufficient_capacity;
        return result;
    }
    if (problem.source_count == 0 || problem.target_count == 0) {
        result.status = Status::invalid_mass;
        return result;
    }

    long double supply_total = 0.0L;
    long double demand_total = 0.0L;
    for (std::uint32_t i = 0; i < problem.source_count; ++i) {
        const double value = problem.supply[i];
        if (!std::isfinite(value)) {
            result.status = Status::non_finite_input;
            result.error_index = i;
            return result;
        }
        if (!(value > 0.0)) {
            result.status = Status::invalid_mass;
            result.error_index = i;
            return result;
        }
        supply_total += static_cast<long double>(value);
    }
    for (std::uint32_t i = 0; i < problem.target_count; ++i) {
        const double value = problem.demand[i];
        if (!std::isfinite(value)) {
            result.status = Status::non_finite_input;
            result.error_index = i;
            return result;
        }
        if (!(value > 0.0)) {
            result.status = Status::invalid_mass;
            result.error_index = i;
            return result;
        }
        demand_total += static_cast<long double>(value);
    }
    if (!std::isfinite(supply_total) || !std::isfinite(demand_total) ||
        supply_total <= 0.0L || demand_total <= 0.0L) {
        result.status = Status::non_finite_input;
        return result;
    }
    const long double scale_total = std::max(supply_total, demand_total);
    const long double balance_error = std::abs(supply_total - demand_total);
    if (balance_error > static_cast<long double>(kInputBalanceTolerance) * scale_total) {
        result.status = Status::infeasible_mass_balance;
        return result;
    }

    double max_cost = 0.0;
    for (std::size_t e = 0; e < problem.edge_count; ++e) {
        const Edge& edge = problem.edges[e];
        if (!std::isfinite(edge.cost)) {
            result.status = Status::non_finite_input;
            result.error_index = e;
            return result;
        }
        if (edge.cost < 0.0) {
            result.status = Status::invalid_cost;
            result.error_index = e;
            return result;
        }
        if (edge.source >= problem.source_count || edge.target >= problem.target_count) {
            result.status = Status::invalid_mass;
            result.error_index = e;
            return result;
        }
        if (edge.cost > max_cost) {
            max_cost = edge.cost;
        }
    }

    source_count = problem.source_count;
    target_count = problem.target_count;
    node_count = source_count + target_count;
    edge_count = problem.edge_count;

    std::fill(outgoing_begin.begin(), outgoing_begin.begin() + node_count + 1, 0);
    for (std::size_t e = 0; e < edge_count; ++e) {
        const Edge& edge = problem.edges[e];
        ++outgoing_begin[static_cast<std::size_t>(edge.source) + 1];
        ++outgoing_begin[static_cast<std::size_t>(source_count) +
                          static_cast<std::size_t>(edge.target) + 1];
    }
    for (std::size_t i = 1; i <= node_count; ++i) {
        outgoing_begin[i] += outgoing_begin[i - 1];
    }
    std::copy(outgoing_begin.begin(), outgoing_begin.begin() + node_count + 1, current.begin());

    const double cost_scale = max_cost > 0.0 ? max_cost : 1.0;
    const double supply_scale = static_cast<double>(supply_total);
    const double demand_scale = static_cast<double>(demand_total);
    supply_normalizer = supply_scale;
    demand_normalizer = demand_scale;
    for (std::uint32_t i = 0; i < source_count; ++i) {
        excess[i] = problem.supply[i] / supply_scale;
        potential[i] = 0.0;
        mass_tolerance[i] =
            std::max(excess[i] * kMassRelativeTolerance,
                     kMassAbsoluteTolerance);
    }
    for (std::uint32_t j = 0; j < target_count; ++j) {
        const std::size_t node = static_cast<std::size_t>(source_count) + j;
        excess[node] = -(problem.demand[j] / demand_scale);
        potential[node] = 0.0;
        mass_tolerance[node] =
            std::max(-excess[node] * kMassRelativeTolerance,
                     kMassAbsoluteTolerance);
    }

    for (std::size_t e = 0; e < edge_count; ++e) {
        const Edge& edge = problem.edges[e];
        const std::uint32_t forward = static_cast<std::uint32_t>(e * 2);
        const std::uint32_t reverse = forward + 1;
        const std::uint32_t u = edge.source;
        const std::uint32_t v = source_count + edge.target;
        head[forward] = v;
        head[reverse] = u;
        const double fractional =
            static_cast<double>(e + 1) * 0.6180339887498948482;
        const double tie_break =
            (fractional - std::floor(fractional)) * kTieBreakAmplitude;
        true_cost[forward] = edge.cost / cost_scale;
        true_cost[reverse] = -true_cost[forward];
        arc_cost[forward] = true_cost[forward] + tie_break;
        arc_cost[reverse] = -arc_cost[forward];
        // Transportation arcs have unlimited capacity. Keeping the forward
        // residual strictly positive prevents an arc from disappearing from
        // the residual graph, which makes the final certificate exact.
        residual[forward] = 2.0;
        residual[reverse] = 0.0;
        adjacency[current[u]++] = forward;
        adjacency[current[v]++] = reverse;
        edge_flow[e] = 0.0;
    }
    std::fill(active.begin(), active.begin() + node_count, 0);
    result.status = Status::optimal;
    return result;
}

bool ExactTransportSolver::Impl::push(std::uint32_t arc, double amount) {
    if (!(amount > 0.0) || !(residual[arc] > 0.0)) {
        return false;
    }
    const std::uint32_t u = head[arc ^ 1U];
    const std::uint32_t v = head[arc];
    residual[arc] -= amount;
    residual[arc ^ 1U] += amount;
    excess[u] -= amount;
    excess[v] += amount;
    return true;
}

double ExactTransportSolver::Impl::send_feasible_path(std::uint32_t source,
                                                     std::uint32_t sink_level) {
    if (!(excess[source] > mass_tolerance[source])) {
        return 0.0;
    }
    std::uint32_t depth = 0;
    predecessor[0] = source;

    while (depth < node_count) {
        const std::uint32_t u = predecessor[depth];
        const bool at_sink =
            u >= source_count && distance[u] > mass_tolerance[u] &&
            relax_count[u] + 1U == sink_level;
        if (at_sink) {
            double bottleneck = std::min(excess[source], distance[u]);
            for (std::uint32_t i = 0; i < depth; ++i) {
                bottleneck = std::min(bottleneck, residual[cycle_arcs[i]]);
            }
            if (!(bottleneck > 0.0)) {
                return 0.0;
            }
            for (std::uint32_t i = 0; i < depth; ++i) {
                const std::uint32_t arc = cycle_arcs[i];
                residual[arc] -= bottleneck;
                residual[arc ^ 1U] += bottleneck;
            }
            excess[source] -= bottleneck;
            distance[u] -= bottleneck;
            if (excess[source] <= mass_tolerance[source]) {
                excess[source] = 0.0;
            }
            if (distance[u] <= mass_tolerance[u]) {
                distance[u] = 0.0;
            }
            return bottleneck;
        }

        std::uint32_t arc = std::numeric_limits<std::uint32_t>::max();
        while (current[u] < outgoing_begin[u + 1]) {
            const std::uint32_t candidate = adjacency[current[u]];
            const std::uint32_t v = head[candidate];
            if (residual[candidate] > 0.0 &&
                relax_count[v] == relax_count[u] + 1U) {
                arc = candidate;
                break;
            }
            ++current[u];
        }
        if (arc != std::numeric_limits<std::uint32_t>::max()) {
            cycle_arcs[depth] = arc;
            ++depth;
            predecessor[depth] = head[arc];
            continue;
        }
        relax_count[u] = std::numeric_limits<std::uint32_t>::max();
        if (depth == 0) {
            return 0.0;
        }
        --depth;
        ++current[predecessor[depth]];
    }
    return 0.0;
}

bool ExactTransportSolver::Impl::find_feasible_flow(const ProblemView& problem) {
    for (std::size_t e = 0; e < edge_count; ++e) {
        const std::uint32_t forward = static_cast<std::uint32_t>(e * 2);
        residual[forward] = 1.0;
        residual[forward + 1U] = 0.0;
    }
    for (std::uint32_t i = 0; i < source_count; ++i) {
        excess[i] = problem.supply[i] / supply_normalizer;
    }
    for (std::uint32_t j = 0; j < target_count; ++j) {
        const std::uint32_t node = source_count + j;
        distance[node] = problem.demand[j] / demand_normalizer;
    }

    const std::uint32_t no_level = std::numeric_limits<std::uint32_t>::max();
    const std::uint32_t queue_capacity = node_count + 1;
    while (true) {
        std::fill(relax_count.begin(), relax_count.begin() + node_count, no_level);
        std::uint32_t queue_head = 0;
        std::uint32_t queue_tail = 0;
        for (std::uint32_t i = 0; i < source_count; ++i) {
            if (excess[i] > mass_tolerance[i]) {
                relax_count[i] = 1;
                active_queue[queue_tail++] = i;
            }
        }
        std::copy(outgoing_begin.begin(), outgoing_begin.begin() + node_count,
                  current.begin());
        std::uint32_t sink_level = no_level;
        while (queue_head != queue_tail) {
            const std::uint32_t u = active_queue[queue_head];
            ++queue_head;
            if (queue_head == queue_capacity) {
                queue_head = 0;
            }
            if (u >= source_count && distance[u] > mass_tolerance[u]) {
                if (relax_count[u] + 1U < sink_level) {
                    sink_level = relax_count[u] + 1U;
                }
                continue;
            }
            for (std::uint32_t pos = outgoing_begin[u];
                 pos < outgoing_begin[u + 1]; ++pos) {
                const std::uint32_t arc = adjacency[pos];
                if (!(residual[arc] > 0.0)) {
                    continue;
                }
                const std::uint32_t v = head[arc];
                if (relax_count[v] != no_level) {
                    continue;
                }
                if (sink_level != no_level &&
                    relax_count[u] + 1U >= sink_level) {
                    continue;
                }
                relax_count[v] = relax_count[u] + 1U;
                active_queue[queue_tail] = v;
                ++queue_tail;
                if (queue_tail == queue_capacity) {
                    queue_tail = 0;
                }
            }
        }
        if (sink_level == no_level) {
            break;
        }

        bool progressed = false;
        for (std::uint32_t source = 0; source < source_count; ++source) {
            if (relax_count[source] != 1 || excess[source] <= mass_tolerance[source]) {
                continue;
            }
            while (excess[source] > mass_tolerance[source]) {
                const double amount =
                    send_feasible_path(source, sink_level);
                if (!(amount > 0.0)) {
                    break;
                }
                progressed = true;
            }
        }
        if (!progressed) {
            break;
        }
    }

    bool feasible = true;
    for (std::uint32_t i = 0; i < source_count; ++i) {
        if (excess[i] > mass_tolerance[i]) {
            feasible = false;
        }
        excess[i] = 0.0;
    }
    for (std::uint32_t j = 0; j < target_count; ++j) {
        const std::uint32_t node = source_count + j;
        if (distance[node] > mass_tolerance[node]) {
            feasible = false;
        }
        distance[node] = 0.0;
    }
    if (!feasible) {
        return false;
    }

    for (std::size_t e = 0; e < edge_count; ++e) {
        const std::uint32_t forward = static_cast<std::uint32_t>(e * 2);
        const double flow = residual[forward + 1U];
        residual[forward] = 2.0 - flow;
        residual[forward + 1U] = flow;
    }
    std::fill(excess.begin(), excess.begin() + node_count, 0.0);
    std::fill(potential.begin(), potential.begin() + node_count, 0.0);
    return true;
}

double ExactTransportSolver::Impl::send_repair_path(std::uint32_t source,
                                                    std::uint32_t sink_level) {
    if (!(excess[source] > mass_tolerance[source])) {
        return 0.0;
    }
    std::uint32_t depth = 0;
    predecessor[0] = source;
    while (depth < node_count) {
        const std::uint32_t u = predecessor[depth];
        if (distance[u] > mass_tolerance[u] &&
            relax_count[u] + 1U == sink_level) {
            double bottleneck = std::min(excess[source], distance[u]);
            for (std::uint32_t i = 0; i < depth; ++i) {
                bottleneck = std::min(bottleneck, residual[cycle_arcs[i]]);
            }
            if (!(bottleneck > 0.0)) {
                return 0.0;
            }
            for (std::uint32_t i = 0; i < depth; ++i) {
                const std::uint32_t arc = cycle_arcs[i];
                residual[arc] -= bottleneck;
                residual[arc ^ 1U] += bottleneck;
            }
            excess[source] -= bottleneck;
            distance[u] -= bottleneck;
            if (excess[source] <= mass_tolerance[source]) {
                excess[source] = 0.0;
            }
            if (distance[u] <= mass_tolerance[u]) {
                distance[u] = 0.0;
            }
            return bottleneck;
        }

        std::uint32_t arc = std::numeric_limits<std::uint32_t>::max();
        while (current[u] < outgoing_begin[u + 1]) {
            const std::uint32_t candidate = adjacency[current[u]];
            const std::uint32_t v = head[candidate];
            if (residual[candidate] > 0.0 &&
                relax_count[v] == relax_count[u] + 1U) {
                arc = candidate;
                break;
            }
            ++current[u];
        }
        if (arc != std::numeric_limits<std::uint32_t>::max()) {
            cycle_arcs[depth] = arc;
            ++depth;
            predecessor[depth] = head[arc];
            continue;
        }
        relax_count[u] = std::numeric_limits<std::uint32_t>::max();
        if (depth == 0) {
            return 0.0;
        }
        --depth;
        ++current[predecessor[depth]];
    }
    return 0.0;
}

bool ExactTransportSolver::Impl::repair_imbalance(const ProblemView& problem) {
    std::fill(excess.begin(), excess.begin() + node_count, 0.0);
    for (std::size_t e = 0; e < edge_count; ++e) {
        const double flow = residual[static_cast<std::uint32_t>(e * 2 + 1)];
        excess[problem.edges[e].source] += flow;
        excess[source_count + problem.edges[e].target] -= flow;
    }
    for (std::uint32_t i = 0; i < source_count; ++i) {
        excess[i] -= problem.supply[i] / supply_normalizer;
    }
    for (std::uint32_t j = 0; j < target_count; ++j) {
        excess[source_count + j] += problem.demand[j] / demand_normalizer;
    }

    for (std::uint32_t u = 0; u < node_count; ++u) {
        const double imbalance = excess[u];
        excess[u] = imbalance < 0.0 ? -imbalance : 0.0;
        distance[u] = imbalance > 0.0 ? imbalance : 0.0;
    }

    const std::uint32_t no_level = std::numeric_limits<std::uint32_t>::max();
    const std::uint32_t queue_capacity = node_count + 1;
    while (true) {
        std::fill(relax_count.begin(), relax_count.begin() + node_count, no_level);
        std::uint32_t queue_head = 0;
        std::uint32_t queue_tail = 0;
        for (std::uint32_t u = 0; u < node_count; ++u) {
            if (excess[u] > mass_tolerance[u]) {
                relax_count[u] = 1;
                active_queue[queue_tail] = u;
                ++queue_tail;
                if (queue_tail == queue_capacity) {
                    queue_tail = 0;
                }
            }
        }
        std::copy(outgoing_begin.begin(), outgoing_begin.begin() + node_count,
                  current.begin());
        std::uint32_t sink_level = no_level;
        while (queue_head != queue_tail) {
            const std::uint32_t u = active_queue[queue_head];
            ++queue_head;
            if (queue_head == queue_capacity) {
                queue_head = 0;
            }
            if (distance[u] > mass_tolerance[u]) {
                if (relax_count[u] + 1U < sink_level) {
                    sink_level = relax_count[u] + 1U;
                }
                continue;
            }
            for (std::uint32_t pos = outgoing_begin[u];
                 pos < outgoing_begin[u + 1]; ++pos) {
                const std::uint32_t arc = adjacency[pos];
                if (!(residual[arc] > 0.0)) {
                    continue;
                }
                const std::uint32_t v = head[arc];
                if (relax_count[v] != no_level) {
                    continue;
                }
                if (sink_level != no_level &&
                    relax_count[u] + 1U >= sink_level) {
                    continue;
                }
                relax_count[v] = relax_count[u] + 1U;
                active_queue[queue_tail] = v;
                ++queue_tail;
                if (queue_tail == queue_capacity) {
                    queue_tail = 0;
                }
            }
        }
        if (sink_level == no_level) {
            break;
        }
        bool progressed = false;
        for (std::uint32_t source = 0; source < node_count; ++source) {
            if (relax_count[source] != 1 ||
                excess[source] <= mass_tolerance[source]) {
                continue;
            }
            while (excess[source] > mass_tolerance[source]) {
                const double amount = send_repair_path(source, sink_level);
                if (!(amount > 0.0)) {
                    break;
                }
                progressed = true;
            }
        }
        if (!progressed) {
            break;
        }
    }

    for (std::uint32_t u = 0; u < node_count; ++u) {
        if (excess[u] > mass_tolerance[u] ||
            distance[u] > mass_tolerance[u]) {
#ifdef EXACT_OT_DEBUG
            std::fprintf(stderr,
                         "repair unresolved node=%u supply=%.17g demand=%.17g\n",
                         static_cast<unsigned>(u), excess[u], distance[u]);
#endif
            return false;
        }
    }
    std::fill(excess.begin(), excess.begin() + node_count, 0.0);
    std::fill(distance.begin(), distance.begin() + node_count, 0.0);
    return true;
}

bool ExactTransportSolver::Impl::optimize_and_certify(std::size_t& cycle_count) {
    const std::uint32_t queue_capacity = node_count + 1;
    for (std::size_t outer = 0; outer < 100000; ++outer) {
        std::fill(distance.begin(), distance.begin() + node_count, 0.0);
        std::fill(predecessor.begin(), predecessor.begin() + node_count,
                  std::numeric_limits<std::uint32_t>::max());
        std::fill(relax_count.begin(), relax_count.begin() + node_count, 0);
        std::fill(in_queue.begin(), in_queue.begin() + node_count, 1);
        for (std::uint32_t u = 0; u < node_count; ++u) {
            active_queue[u] = u;
        }
        std::uint32_t queue_head = 0;
        std::uint32_t queue_tail = node_count;

        bool cycle_found = false;
        std::uint32_t cycle_probe = 0;
        while (queue_head != queue_tail && !cycle_found) {
            const std::uint32_t u = active_queue[queue_head];
            ++queue_head;
            if (queue_head == queue_capacity) {
                queue_head = 0;
            }
            in_queue[u] = 0;

            for (std::uint32_t pos = outgoing_begin[u];
                 pos < outgoing_begin[u + 1]; ++pos) {
                const std::uint32_t arc = adjacency[pos];
                if (!(residual[arc] > 0.0)) {
                    continue;
                }
                const std::uint32_t v = head[arc];
                const double candidate = distance[u] + true_cost[arc];
                if (candidate < distance[v] - kCycleTolerance) {
                    distance[v] = candidate;
                    predecessor[v] = arc;
                    ++relax_count[v];
                    if (!in_queue[v]) {
                        in_queue[v] = 1;
                        active_queue[queue_tail] = v;
                        ++queue_tail;
                        if (queue_tail == queue_capacity) {
                            queue_tail = 0;
                        }
                    }
                    if (relax_count[v] > node_count) {
                        std::uint32_t cursor = v;
                        bool valid = true;
                        for (std::uint32_t step = 0; step < node_count; ++step) {
                            const std::uint32_t arc = predecessor[cursor];
                            if (arc == std::numeric_limits<std::uint32_t>::max()) {
                                valid = false;
                                break;
                            }
                            cursor = head[arc ^ 1U];
                        }
                        if (valid) {
                            cycle_found = true;
                            cycle_probe = cursor;
                        } else {
                            relax_count[v] = 0;
                        }
                    }
                }
            }
        }

        if (!cycle_found) {
            std::copy(distance.begin(), distance.begin() + node_count,
                      potential.begin());
            return true;
        }

        const std::uint32_t cycle_start = cycle_probe;
        std::uint32_t cursor = cycle_start;
        std::size_t arc_count = 0;
        double cycle_cost = 0.0;
        bool valid_cycle = true;
        do {
            const std::uint32_t arc = predecessor[cursor];
            if (arc == std::numeric_limits<std::uint32_t>::max() ||
                arc_count >= node_count) {
                valid_cycle = false;
                break;
            }
            cycle_arcs[arc_count++] = arc;
            cycle_cost += true_cost[arc];
            cursor = head[arc ^ 1U];
        } while (cursor != cycle_start);
        if (!valid_cycle || arc_count == 0 || cycle_cost >= -kCycleTolerance) {
#ifdef EXACT_OT_DEBUG
            if (outer < 8) {
                std::fprintf(stderr,
                             "skip cycle outer=%zu valid=%d arcs=%zu cost=%.17g\n",
                             outer, valid_cycle ? 1 : 0, arc_count,
                             cycle_cost);
            }
#endif
            continue;
        }

        double bottleneck = std::numeric_limits<double>::infinity();
        for (std::size_t i = 0; i < arc_count; ++i) {
            bottleneck = std::min(bottleneck, residual[cycle_arcs[i]]);
        }
        if (!(bottleneck > 0.0)) {
            return false;
        }
#ifdef EXACT_OT_DEBUG
        if (outer < 8) {
            std::fprintf(stderr,
                         "cancel cycle outer=%zu arcs=%zu cost=%.17g bottleneck=%.17g\n",
                         outer, arc_count, cycle_cost, bottleneck);
        }
#endif
        for (std::size_t i = 0; i < arc_count; ++i) {
            const std::uint32_t arc = cycle_arcs[i];
            residual[arc] -= bottleneck;
            residual[arc ^ 1U] += bottleneck;
        }
        ++cycle_count;
    }
    return false;
}

bool ExactTransportSolver::Impl::balance_positive_support(
    const ProblemView& problem) {
    double final_error = 0.0;
    std::uint32_t final_node = 0;
    for (std::uint32_t pass = 0; pass < 48; ++pass) {
        double max_relative_error = 0.0;
        std::fill(excess.begin(), excess.begin() + node_count, 0.0);
        for (std::size_t e = 0; e < edge_count; ++e) {
            const double flow = residual[static_cast<std::uint32_t>(e * 2 + 1)];
            excess[problem.edges[e].source] += flow;
            excess[source_count + problem.edges[e].target] += flow;
        }

        for (std::uint32_t i = 0; i < source_count; ++i) {
            const double target = problem.supply[i] / supply_normalizer;
            if (excess[i] > 0.0) {
                const double scale = target / excess[i];
                for (std::uint32_t pos = outgoing_begin[i];
                     pos < outgoing_begin[i + 1]; ++pos) {
                    const std::uint32_t arc = adjacency[pos];
                    const double flow = residual[arc ^ 1U] * scale;
                    residual[arc] = 2.0 - flow;
                    residual[arc ^ 1U] = flow;
                }
            }
            const double error = std::abs(excess[i] - target) /
                                 std::max(target, 1e-300);
            if (error > final_error) {
                final_error = error;
                final_node = i;
            }
            max_relative_error = std::max(max_relative_error, error);
        }
        final_error = 0.0;
        for (std::uint32_t u = 0; u < node_count; ++u) {
            double value = 0.0;
            for (std::uint32_t pos = outgoing_begin[u];
                 pos < outgoing_begin[u + 1]; ++pos) {
                const std::uint32_t arc = adjacency[pos];
                value += u < source_count ? residual[arc ^ 1U] : residual[arc];
            }
            const double target = u < source_count
                                      ? problem.supply[u] / supply_normalizer
                                      : problem.demand[u - source_count] /
                                            demand_normalizer;
            const double error =
                std::abs(value - target) / std::max(target, 1e-300);
            if (error > final_error) {
                final_error = error;
                final_node = u;
            }
            max_relative_error = std::max(max_relative_error, error);
        }

        std::fill(excess.begin(), excess.begin() + node_count, 0.0);
        for (std::size_t e = 0; e < edge_count; ++e) {
            const double flow = residual[static_cast<std::uint32_t>(e * 2 + 1)];
            excess[source_count + problem.edges[e].target] += flow;
        }
        for (std::uint32_t j = 0; j < target_count; ++j) {
            const std::uint32_t node = source_count + j;
            const double target = problem.demand[j] / demand_normalizer;
            if (excess[node] > 0.0) {
                const double scale = target / excess[node];
                for (std::uint32_t pos = outgoing_begin[node];
                     pos < outgoing_begin[node + 1]; ++pos) {
                    const std::uint32_t arc = adjacency[pos];
                    const double flow = residual[arc] * scale;
                    residual[arc ^ 1U] = 2.0 - flow;
                    residual[arc] = flow;
                }
            }
            const double error = std::abs(excess[node] - target) /
                                 std::max(target, 1e-300);
            max_relative_error = std::max(max_relative_error, error);
        }
        std::fill(excess.begin(), excess.begin() + node_count, 0.0);
        for (std::size_t e = 0; e < edge_count; ++e) {
            excess[problem.edges[e].source] +=
                residual[static_cast<std::uint32_t>(e * 2 + 1)];
        }
        for (std::uint32_t i = 0; i < source_count; ++i) {
            const double target = problem.supply[i] / supply_normalizer;
            const double error =
                std::abs(excess[i] - target) / std::max(target, 1e-300);
            max_relative_error = std::max(max_relative_error, error);
        }
        if (max_relative_error <= 1e-14) {
            break;
        }
    }
#ifdef EXACT_OT_DEBUG
    if (final_error > 1e-12) {
        std::fprintf(stderr, "balance final error=%.17g node=%u\n",
                     final_error, static_cast<unsigned>(final_node));
    }
#endif

    std::fill(excess.begin(), excess.begin() + node_count, 0.0);
    for (std::size_t e = 0; e < edge_count; ++e) {
        const double flow = residual[static_cast<std::uint32_t>(e * 2 + 1)];
        excess[problem.edges[e].source] += flow;
        excess[source_count + problem.edges[e].target] -= flow;
    }
    for (std::uint32_t i = 0; i < source_count; ++i) {
        excess[i] -= problem.supply[i] / supply_normalizer;
    }
    for (std::uint32_t j = 0; j < target_count; ++j) {
        excess[source_count + j] += problem.demand[j] / demand_normalizer;
    }

    std::fill(active.begin(), active.begin() + node_count, 0);
    std::fill(predecessor.begin(), predecessor.begin() + node_count,
              std::numeric_limits<std::uint32_t>::max());
    std::uint32_t order_count = 0;
    const std::uint32_t queue_capacity = node_count + 1;
    for (std::uint32_t root = 0; root < node_count; ++root) {
        if (active[root] != 0) {
            continue;
        }
        std::uint32_t queue_head = 0;
        std::uint32_t queue_tail = 0;
        active_queue[queue_tail++] = root;
        active[root] = 1;
        while (queue_head != queue_tail) {
            const std::uint32_t u = active_queue[queue_head];
            ++queue_head;
            if (queue_head == queue_capacity) {
                queue_head = 0;
            }
            cycle_arcs[order_count++] = u;
            for (std::uint32_t pos = outgoing_begin[u];
                 pos < outgoing_begin[u + 1]; ++pos) {
                const std::uint32_t arc = adjacency[pos];
                const std::uint32_t edge = arc >> 1U;
                if (!(residual[edge * 2U + 1U] > 0.0)) {
                    continue;
                }
                const std::uint32_t v = head[arc];
                if (active[v] == 0) {
                    active[v] = 1;
                    predecessor[v] = arc;
                    active_queue[queue_tail] = v;
                    ++queue_tail;
                    if (queue_tail == queue_capacity) {
                        queue_tail = 0;
                    }
                }
            }
        }
    }
    for (std::uint32_t pass = 0; pass < 3; ++pass) {
        for (std::uint32_t index = order_count; index > 0; --index) {
            const std::uint32_t child = cycle_arcs[index - 1];
            const std::uint32_t parent_arc = predecessor[child];
            if (parent_arc == std::numeric_limits<std::uint32_t>::max()) {
                continue;
            }
            const std::uint32_t edge = parent_arc >> 1U;
            const std::uint32_t forward = edge * 2U;
            const std::uint32_t edge_source = head[forward ^ 1U];
            const std::uint32_t edge_target = head[forward];
            double delta = child == edge_source ? -excess[child] : excess[child];
            if (delta > 0.0) {
                delta = std::min(delta, residual[forward]);
            } else if (delta < 0.0) {
                delta = -std::min(-delta, residual[forward ^ 1U]);
            }
            residual[forward] -= delta;
            residual[forward ^ 1U] += delta;
            excess[edge_source] += delta;
            excess[edge_target] -= delta;
        }
    }
    return true;
}

bool ExactTransportSolver::Impl::refine(double epsilon, std::size_t& relabel_count) {
    refine_stalled = false;
    const std::size_t relabel_limit =
        static_cast<std::size_t>(node_count) * 64U + 1024U;
    const std::size_t initial_relabels = relabel_count;
    bool has_negative_residual = false;
    bool has_imbalance = false;
    // Saturate every negative reduced-cost residual arc. After this sweep all
    // residual reduced costs are non-negative, which restores the invariant
    // needed for the epsilon-optimal discharge phase.
    for (std::uint32_t u = 0; u < node_count; ++u) {
        if (std::abs(excess[u]) <= mass_tolerance[u]) {
            excess[u] = 0.0;
        } else {
            has_imbalance = true;
        }
        for (std::uint32_t pos = outgoing_begin[u]; pos < outgoing_begin[u + 1]; ++pos) {
            const std::uint32_t arc = adjacency[pos];
            if (residual[arc] > 0.0 &&
                arc_cost[arc] + potential[u] - potential[head[arc]] < 0.0) {
                has_negative_residual = true;
                push(arc, residual[arc]);
            }
        }
        current[u] = outgoing_begin[u];
        active[u] = 0;
    }
    if (!has_negative_residual && !has_imbalance) {
        result.status = Status::optimal;
        return true;
    }

    std::uint32_t queue_head = 0;
    std::uint32_t queue_tail = 0;
    const std::uint32_t queue_capacity = node_count + 1;
    for (std::uint32_t u = 0; u < node_count; ++u) {
        if (excess[u] > 0.0) {
            active_queue[queue_tail++] = u;
            active[u] = 1;
        }
        if (queue_tail == queue_capacity) {
            queue_tail = 0;
        }
    }
    std::uint32_t queue_size = 0;
    for (std::uint32_t u = 0; u < node_count; ++u) {
        queue_size += active[u] != 0 ? 1U : 0U;
    }

    while (true) {
    while (queue_size != 0) {
        const std::uint32_t u = active_queue[queue_head];
        active_queue[queue_head] = 0;
        ++queue_head;
        if (queue_head == queue_capacity) {
            queue_head = 0;
        }
        --queue_size;
        active[u] = 0;

        while (excess[u] > mass_tolerance[u]) {
            bool pushed = false;
            std::uint32_t position = current[u];
            while (position < outgoing_begin[u + 1]) {
                const std::uint32_t arc = adjacency[position];
                const std::uint32_t v = head[arc];
                const double reduced =
                    arc_cost[arc] + potential[u] - potential[v];
                if (residual[arc] > 0.0 && reduced < 0.0) {
                    const double amount = std::min(excess[u], residual[arc]);
                    push(arc, amount);
                    pushed = true;
                    if (excess[v] > mass_tolerance[v] && !active[v]) {
                        active_queue[queue_tail] = v;
                        ++queue_tail;
                        if (queue_tail == queue_capacity) {
                            queue_tail = 0;
                        }
                        ++queue_size;
                        active[v] = 1;
                    }
                    break;
                }
                ++position;
            }
            current[u] = position;
            if (excess[u] <= mass_tolerance[u]) {
                excess[u] = 0.0;
                break;
            }
            if (pushed) {
                continue;
            }

            double best = -std::numeric_limits<double>::infinity();
            for (std::uint32_t pos = outgoing_begin[u]; pos < outgoing_begin[u + 1]; ++pos) {
                const std::uint32_t arc = adjacency[pos];
                if (residual[arc] > 0.0) {
                    const double candidate =
                        potential[head[arc]] - arc_cost[arc] - epsilon;
                    if (candidate > best) {
                        best = candidate;
                    }
                }
            }
            if (!std::isfinite(best)) {
#ifdef EXACT_OT_DEBUG
                std::fprintf(stderr,
                             "stranded node=%u excess=%.17g src=%d eps=%.17g degree=%u\n",
                             static_cast<unsigned>(u), excess[u],
                             u < source_count ? 1 : 0, epsilon,
                             static_cast<unsigned>(outgoing_begin[u + 1] -
                                                   outgoing_begin[u]));
#endif
                result.status = Status::optimal;
                refine_stalled = true;
                return false;
            }
            potential[u] = best;
            current[u] = outgoing_begin[u];
            ++relabel_count;
            if (relabel_count - initial_relabels > relabel_limit) {
#ifdef EXACT_OT_DEBUG
                std::fprintf(stderr,
                             "relabel limit node=%u excess=%.17g degree=%u\n",
                             static_cast<unsigned>(u), excess[u],
                             static_cast<unsigned>(outgoing_begin[u + 1] -
                                                   outgoing_begin[u]));
                for (std::uint32_t pos = outgoing_begin[u];
                     pos < outgoing_begin[u + 1]; ++pos) {
                    const std::uint32_t arc = adjacency[pos];
                    std::fprintf(stderr,
                                 "  arc=%u %u->%u resid=%.17g rc=%.17g p=(%.17g,%.17g)\n",
                                 static_cast<unsigned>(arc),
                                 static_cast<unsigned>(head[arc ^ 1U]),
                                 static_cast<unsigned>(head[arc]), residual[arc],
                                 arc_cost[arc] + potential[u] -
                                     potential[head[arc]],
                                 potential[u], potential[head[arc]]);
                }
#endif
                result.status = Status::optimal;
                refine_stalled = true;
                return false;
            }
        }
    }
    bool requeued = false;
    for (std::uint32_t u = 0; u < node_count; ++u) {
        if (excess[u] > mass_tolerance[u] && !active[u]) {
            active_queue[queue_tail] = u;
            ++queue_tail;
            if (queue_tail == queue_capacity) {
                queue_tail = 0;
            }
            ++queue_size;
            active[u] = 1;
            requeued = true;
        }
    }
    if (!requeued) {
        break;
    }
    }
#ifdef EXACT_OT_DEBUG
    {
        long double pos = 0.0L;
        long double neg = 0.0L;
        std::size_t pos_count = 0;
        std::size_t neg_count = 0;
        for (std::uint32_t u = 0; u < node_count; ++u) {
            if (excess[u] > 0.0) {
                pos += excess[u];
                ++pos_count;
            } else if (excess[u] < 0.0) {
                neg += excess[u];
                ++neg_count;
            }
        }
        if (pos_count != 0 || neg_count != 0) {
            std::fprintf(stderr,
                         "refine eps=%.17g pos=%.17Lg (%zu) neg=%.17Lg (%zu) relabels=%zu queue_size=%u\n",
                         epsilon, pos, pos_count, neg, neg_count,
                         relabel_count - initial_relabels,
                         static_cast<unsigned>(queue_size));
            for (std::uint32_t u = 0; u < node_count; ++u) {
                if (excess[u] > 0.0 && pos_count <= 8) {
                    std::fprintf(stderr, "  pos node=%u e=%.17g active=%u deg=%u first_arc=%u\n",
                                 static_cast<unsigned>(u), excess[u],
                                 static_cast<unsigned>(active[u]),
                                 static_cast<unsigned>(outgoing_begin[u + 1] -
                                                       outgoing_begin[u]),
                                 static_cast<unsigned>(current[u]));
                }
            }
        }
        double min_reduced = 0.0;
        std::uint32_t min_arc = 0;
        for (std::uint32_t u = 0; u < node_count; ++u) {
            for (std::uint32_t pos = outgoing_begin[u];
                 pos < outgoing_begin[u + 1]; ++pos) {
                const std::uint32_t arc = adjacency[pos];
                if (residual[arc] > 0.0) {
                    const double reduced =
                        arc_cost[arc] + potential[u] - potential[head[arc]];
                    if (reduced < min_reduced) {
                        min_reduced = reduced;
                        min_arc = arc;
                    }
                }
            }
        }
        if (min_reduced < -epsilon * 1.0001 && epsilon > 0.0) {
            std::fprintf(stderr,
                         "epsilon invariant broken eps=%.17g min_rc=%.17g arc=%u\n",
                         epsilon, min_reduced, static_cast<unsigned>(min_arc));
        }
    }
#endif
    result.status = Status::optimal;
    return false;
}

void ExactTransportSolver::Impl::clear_certificate() {
    result.hall_certificate = HallCertificate{};
    result.hall_certificate.source_mask = certificate_mask.data();
    result.hall_certificate.source_indices = certificate_indices.data();
    std::fill(certificate_mask.begin(), certificate_mask.end(), std::uint8_t{0});
}

Result ExactTransportSolver::Impl::finish(const ProblemView& problem, double total_mass,
                                         double cost_scale, std::size_t rounds,
                                         std::size_t relabels) {
    long double primal = 0.0L;
    for (std::size_t e = 0; e < edge_count; ++e) {
        const std::uint32_t reverse = static_cast<std::uint32_t>(e * 2 + 1);
        double flow = residual[reverse];
        if (flow < 0.0 && flow > -1e-18) {
            flow = 0.0;
        }
        edge_flow[e] = flow * total_mass;
        primal += static_cast<long double>(edge_flow[e]) *
                  static_cast<long double>(problem.edges[e].cost);
    }
    result.total_transport_cost = static_cast<double>(primal);
    result.primal_objective = static_cast<double>(primal);

    long double dual = 0.0L;
    const double potential_to_cost = cost_scale;
    for (std::uint32_t i = 0; i < source_count; ++i) {
        dual -= static_cast<long double>(problem.supply[i]) *
                static_cast<long double>(potential[i] * potential_to_cost);
    }
    for (std::uint32_t j = 0; j < target_count; ++j) {
        dual += static_cast<long double>(problem.demand[j]) *
                static_cast<long double>(
                    potential[source_count + j] * potential_to_cost);
    }
    result.dual_objective = static_cast<double>(dual);
    const long double gap_num = std::abs(primal - dual);
    const long double gap_den =
        std::max(std::abs(primal), std::abs(dual));
    result.normalized_duality_gap =
        static_cast<double>(gap_den > 0.0L ? gap_num / gap_den : 0.0L);

    long double conservation = 0.0L;
    std::uint32_t conservation_node = 0;
    std::fill(excess.begin(), excess.begin() + node_count, 0.0);
    for (std::size_t e = 0; e < edge_count; ++e) {
        const double flow = static_cast<double>(edge_flow[e]);
        excess[problem.edges[e].source] += flow;
        excess[source_count + problem.edges[e].target] -= flow;
    }
    for (std::uint32_t i = 0; i < source_count; ++i) {
        const long double supplied = static_cast<long double>(problem.supply[i]);
        const long double denominator =
            std::max(supplied, static_cast<long double>(total_mass) * 1e-300L);
        const long double error =
            std::abs(static_cast<long double>(excess[i]) - supplied) / denominator;
        if (error > conservation) {
            conservation = error;
            conservation_node = i;
        }
    }
    for (std::uint32_t j = 0; j < target_count; ++j) {
        const std::uint32_t node = source_count + j;
        const long double demanded = static_cast<long double>(problem.demand[j]);
        const long double denominator =
            std::max(demanded, static_cast<long double>(total_mass) * 1e-300L);
        const long double error =
            std::abs(static_cast<long double>(-excess[node]) - demanded) /
            denominator;
        if (error > conservation) {
            conservation = error;
            conservation_node = node;
        }
    }
    result.max_conservation_error = static_cast<double>(conservation);
    result.error_index = conservation_node;
#ifdef EXACT_OT_DEBUG
    {
        const double mass = conservation_node < source_count
                                ? problem.supply[conservation_node]
                                : problem.demand[conservation_node - source_count];
        const double normalized_mass = mass / total_mass;
        const double actual =
            conservation_node < source_count
                ? static_cast<double>(excess[conservation_node])
                : -static_cast<double>(excess[conservation_node]);
        std::fprintf(stderr,
                     "conservation node=%u mass=%.17g normalized_mass=%.17g err=%.17g imbalance=%.17g\n",
                     static_cast<unsigned>(conservation_node), mass,
                     normalized_mass, static_cast<double>(conservation),
                     actual);
    }
#endif

    double max_dual_violation = 0.0;
    double max_complementarity = 0.0;
    for (std::size_t e = 0; e < edge_count; ++e) {
        const Edge& edge = problem.edges[e];
        const std::uint32_t u = edge.source;
        const std::uint32_t v = source_count + edge.target;
        const double normalized_cost = edge.cost / cost_scale;
        const double difference = potential[v] - potential[u];
        const double violation = difference - normalized_cost;
        if (violation > max_dual_violation) {
            max_dual_violation = violation;
        }
        const double complementarity = std::abs(violation);
        if (edge_flow[e] > 0.0 && complementarity > max_complementarity) {
            max_complementarity = complementarity;
        }
    }
    result.max_dual_violation = max_dual_violation;
    result.max_complementarity_error = max_complementarity;

    for (std::uint32_t i = 0; i < node_count; ++i) {
        potential[i] *= potential_to_cost;
    }
    result.edge_flow = edge_flow.data();
    result.source_potential = potential.data();
    result.target_potential = potential.data() + source_count;
    result.scaling_rounds = rounds;
    result.relabel_count = relabels;
    return result;
}

void ExactTransportSolver::Impl::fill_external(const SolutionView& output) {
    if (output.edge_flow != nullptr && output.edge_flow_capacity >= edge_count) {
        std::copy(edge_flow.begin(), edge_flow.begin() + edge_count, output.edge_flow);
    }
    if (output.source_potential != nullptr &&
        output.source_potential_capacity >= source_count) {
        std::copy(potential.begin(), potential.begin() + source_count,
                  output.source_potential);
    }
    if (output.target_potential != nullptr &&
        output.target_potential_capacity >= target_count) {
        std::copy(potential.begin() + source_count,
                  potential.begin() + node_count, output.target_potential);
    }
    if (output.violating_source_mask != nullptr &&
        output.violating_source_mask_capacity >= source_count) {
        std::copy(certificate_mask.begin(),
                  certificate_mask.begin() + source_count,
                  output.violating_source_mask);
    }
    const std::size_t cert_count = result.hall_certificate.source_index_count;
    if (output.violating_source_indices != nullptr &&
        output.violating_source_index_capacity >= cert_count) {
        std::copy(certificate_indices.begin(), certificate_indices.begin() + cert_count,
                  output.violating_source_indices);
    }
}

Result ExactTransportSolver::Impl::solve(const ProblemView& problem,
                                         const SolutionView* output) {
    result = validate_and_build(problem);
    if (result.status != Status::optimal) {
        if (output != nullptr) {
            fill_external(*output);
        }
        return result;
    }

    long double supply_total = 0.0L;
    long double demand_total = 0.0L;
    for (std::uint32_t i = 0; i < source_count; ++i) {
        supply_total += static_cast<long double>(problem.supply[i]);
    }
    for (std::uint32_t j = 0; j < target_count; ++j) {
        demand_total += static_cast<long double>(problem.demand[j]);
    }
    const double total_mass = static_cast<double>(supply_total);

    double max_cost = 0.0;
    for (std::size_t e = 0; e < edge_count; ++e) {
        max_cost = std::max(max_cost, problem.edges[e].cost);
    }
    const double cost_scale = max_cost > 0.0 ? max_cost : 1.0;

    if (!find_feasible_flow(problem)) {
        result.status = Status::infeasible_support;
        if (output != nullptr) {
            fill_external(*output);
        }
        return result;
    }

    std::size_t relabels = 0;
    std::size_t rounds = 0;
    double epsilon = 1.0;
    bool certified = false;
    while (true) {
        certified = refine(epsilon, relabels);
        ++rounds;
        if (result.status != Status::optimal) {
            if (output != nullptr) {
                fill_external(*output);
            }
            return result;
        }
        if (refine_stalled) {
            if (!repair_imbalance(problem)) {
                result.status = Status::numerical_failure;
                return result;
            }
        }
        if (certified || epsilon <= kFinalEpsilon) {
            break;
        }
        epsilon = std::max(epsilon * kScalingFactor, kFinalEpsilon);
    }

    if (!repair_imbalance(problem)) {
        result.status = Status::numerical_failure;
        return result;
    }
    if (!balance_positive_support(problem)) {
        result.status = Status::numerical_failure;
        return result;
    }
    std::size_t cycles = 0;
    if (!optimize_and_certify(cycles)) {
        result.status = Status::numerical_failure;
        return result;
    }
#ifdef EXACT_OT_DEBUG
    {
        double max_excess = 0.0;
        std::uint32_t max_node = 0;
        for (std::uint32_t u = 0; u < node_count; ++u) {
            if (std::abs(excess[u]) > max_excess) {
                max_excess = std::abs(excess[u]);
                max_node = u;
            }
        }
        std::fprintf(stderr, "post-opt excess=%.17g node=%u cycles=%zu\n",
                     max_excess, static_cast<unsigned>(max_node), cycles);
    }
#endif
    return finish(problem, total_mass, cost_scale, rounds + cycles, relabels);
}

ExactTransportSolver::ExactTransportSolver() : impl_(new Impl()) {}

ExactTransportSolver::ExactTransportSolver(const Capacity& capacity)
    : impl_(new Impl()) {
    impl_->allocate(capacity);
}

ExactTransportSolver::~ExactTransportSolver() { delete impl_; }

ExactTransportSolver::ExactTransportSolver(ExactTransportSolver&& other) noexcept
    : impl_(other.impl_) {
    other.impl_ = nullptr;
}

ExactTransportSolver& ExactTransportSolver::operator=(
    ExactTransportSolver&& other) noexcept {
    if (this != &other) {
        delete impl_;
        impl_ = other.impl_;
        other.impl_ = nullptr;
    }
    return *this;
}

void ExactTransportSolver::configure(const Capacity& capacity) {
    if (impl_ == nullptr) {
        impl_ = new Impl();
    }
    impl_->allocate(capacity);
}

Capacity ExactTransportSolver::capacity() const {
    return impl_ != nullptr ? impl_->cap : Capacity{};
}

Result ExactTransportSolver::solve(const ProblemView& problem) {
    return impl_->solve(problem, nullptr);
}

Result ExactTransportSolver::solve(const ProblemView& problem,
                                   const SolutionView& output) {
    if (output.edge_flow != nullptr && output.edge_flow_capacity < problem.edge_count) {
        Result result{};
        result.status = Status::insufficient_capacity;
        return result;
    }
    if (output.source_potential != nullptr &&
        output.source_potential_capacity < problem.source_count) {
        Result result{};
        result.status = Status::insufficient_capacity;
        return result;
    }
    if (output.target_potential != nullptr &&
        output.target_potential_capacity < problem.target_count) {
        Result result{};
        result.status = Status::insufficient_capacity;
        return result;
    }
    return impl_->solve(problem, &output);
}

const char* status_name(Status status) {
    switch (status) {
        case Status::optimal:
            return "optimal";
        case Status::infeasible_mass_balance:
            return "infeasible_mass_balance";
        case Status::infeasible_support:
            return "infeasible_support";
        case Status::invalid_mass:
            return "invalid_mass";
        case Status::invalid_cost:
            return "invalid_cost";
        case Status::non_finite_input:
            return "non_finite_input";
        case Status::insufficient_capacity:
            return "insufficient_capacity";
        case Status::numerical_failure:
            return "numerical_failure";
    }
    return "unknown";
}

}  // namespace exact_ot
