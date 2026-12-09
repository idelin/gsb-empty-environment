#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace cpm {

using NodeId = std::uint32_t;
using EdgeId = std::uint32_t;

struct Graph {
    std::uint32_t node_count = 0;
    std::vector<double> duration;
    std::vector<std::uint32_t> edge_from;
    std::vector<std::uint32_t> edge_to;
    std::vector<double> edge_delay;
};

enum class PerturbationType : std::uint8_t {
    NodeDurationDelta = 0,
    EdgeDelayDelta = 1,
    NodeDurationSet = 2,
    EdgeDelaySet = 3,
};

struct Perturbation {
    PerturbationType type = PerturbationType::NodeDurationDelta;
    std::uint32_t target = 0;
    double value = 0.0;

    static Perturbation node_delta(std::uint32_t node, double delta) {
        return {PerturbationType::NodeDurationDelta, node, delta};
    }

    static Perturbation edge_delta(std::uint32_t edge, double delta) {
        return {PerturbationType::EdgeDelayDelta, edge, delta};
    }

    static Perturbation node_set(std::uint32_t node, double new_duration) {
        return {PerturbationType::NodeDurationSet, node, new_duration};
    }

    static Perturbation edge_set(std::uint32_t edge, double new_delay) {
        return {PerturbationType::EdgeDelaySet, edge, new_delay};
    }
};

struct Timing {
    double makespan = 0.0;
    std::vector<double> earliest_start;
    std::vector<double> latest_start;
    std::vector<double> total_float;
    std::vector<double> free_float;
    std::vector<std::uint8_t> critical;
};

struct PerturbationResult {
    double new_makespan = 0.0;
    double increment = 0.0;
};

struct BatchResult {
    Timing timing;
    std::vector<PerturbationResult> effects;
};

enum class ErrorCode {
    Ok = 0,
    InvalidNodeCount,
    InvalidArraySize,
    InvalidDuration,
    InvalidEdgeIndex,
    InvalidDelay,
    DuplicateEdge,
    Cycle,
    InvalidPerturbation,
    TooLarge,
};

class CpmError : public std::invalid_argument {
public:
    ErrorCode code;

    CpmError(ErrorCode error_code, const std::string& message)
        : std::invalid_argument(message), code(error_code) {}
};

namespace detail {

constexpr std::uint32_t kNoEdge =
    std::numeric_limits<std::uint32_t>::max();

struct Query {
    double value = 0.0;
    double base_weight = 0.0;
    double side_best = 0.0;
    std::uint32_t candidate_id = 0;
    std::uint32_t cut = 0;
    std::uint32_t owner = 0;
    std::uint32_t leaf = 0;
    std::uint8_t flags = 0;
};

struct Candidate {
    std::uint32_t candidate_id = 0;
    std::int32_t leaf_left = -1;
    std::int32_t leaf_right = -1;
};

inline std::uint64_t double_sort_key(double value) {
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    if ((bits & (1ULL << 63)) != 0) return ~bits;
    return bits ^ (1ULL << 63);
}

inline void radix_sort_candidate_order_descending(
    std::vector<std::uint32_t>& order,
    const std::vector<Candidate>& candidates,
    const std::vector<double>& containment) {
    const std::size_t count = candidates.size();
    if (count <= 1) return;

    std::vector<std::uint32_t> temp(count);
    for (int shift = 0; shift < 64; shift += 16) {
        std::array<std::uint32_t, 65536> frequency{};
        for (std::uint32_t candidate_index : order) {
            const Candidate& candidate = candidates[candidate_index];
            const std::uint64_t key =
                double_sort_key(containment[candidate.candidate_id]);
            const std::uint32_t digit =
                static_cast<std::uint32_t>((key >> shift) & 0xFFFFULL);
            ++frequency[digit];
        }

        std::array<std::uint32_t, 65537> position{};
        for (std::uint32_t digit = 0; digit < 65536; ++digit) {
            position[digit + 1] = position[digit] + frequency[digit];
        }

        for (std::uint32_t candidate_index : order) {
            const Candidate& candidate = candidates[candidate_index];
            const std::uint64_t key =
                double_sort_key(containment[candidate.candidate_id]);
            const std::uint32_t digit =
                static_cast<std::uint32_t>((key >> shift) & 0xFFFFULL);
            temp[position[digit]++] = candidate_index;
        }
        order.swap(temp);
    }

    std::reverse(order.begin(), order.end());
}

inline void validate_graph(const Graph& graph) {
    const std::uint32_t node_count = graph.node_count;
    if (node_count == 0) {
        throw CpmError(ErrorCode::InvalidNodeCount,
                       "node_count must be positive");
    }
    if (node_count > (1U << 30)) {
        throw CpmError(ErrorCode::TooLarge,
                       "node_count exceeds the supported compact index range");
    }
    if (graph.duration.size() != node_count) {
        throw CpmError(ErrorCode::InvalidArraySize,
                       "duration array size must equal node_count");
    }

    const std::size_t edge_count = graph.edge_from.size();
    if (graph.edge_to.size() != edge_count ||
        graph.edge_delay.size() != edge_count) {
        throw CpmError(ErrorCode::InvalidArraySize,
                       "edge_from, edge_to and edge_delay must have equal sizes");
    }
    if (edge_count > static_cast<std::size_t>(UINT32_MAX)) {
        throw CpmError(ErrorCode::TooLarge, "edge count exceeds uint32 range");
    }

    for (std::uint32_t node = 0; node < node_count; ++node) {
        const double duration = graph.duration[node];
        if (!std::isfinite(duration) || duration < 0.0) {
            throw CpmError(ErrorCode::InvalidDuration,
                           "node duration must be finite and nonnegative at node " +
                               std::to_string(node));
        }
    }

    for (std::uint32_t edge = 0; edge < edge_count; ++edge) {
        const std::uint32_t from = graph.edge_from[edge];
        const std::uint32_t to = graph.edge_to[edge];
        const double delay = graph.edge_delay[edge];
        if (from >= node_count || to >= node_count) {
            throw CpmError(ErrorCode::InvalidEdgeIndex,
                           "edge " + std::to_string(edge) +
                               " references an invalid node index");
        }
        if (!std::isfinite(delay) || delay < 0.0) {
            throw CpmError(ErrorCode::InvalidDelay,
                           "edge delay must be finite and nonnegative at edge " +
                               std::to_string(edge));
        }
    }
}

inline void validate_perturbations(
    const std::vector<Perturbation>& perturbations,
    std::uint32_t node_count,
    std::uint32_t edge_count) {
    for (std::uint32_t index = 0; index < perturbations.size(); ++index) {
        const Perturbation& perturbation = perturbations[index];
        const bool is_node =
            perturbation.type == PerturbationType::NodeDurationDelta ||
            perturbation.type == PerturbationType::NodeDurationSet;
        const bool is_edge =
            perturbation.type == PerturbationType::EdgeDelayDelta ||
            perturbation.type == PerturbationType::EdgeDelaySet;
        if (!is_node && !is_edge) {
            throw CpmError(ErrorCode::InvalidPerturbation,
                           "unknown perturbation type at index " +
                               std::to_string(index));
        }
        if (is_node && perturbation.target >= node_count) {
            throw CpmError(ErrorCode::InvalidPerturbation,
                           "node perturbation target is out of range at index " +
                               std::to_string(index));
        }
        if (is_edge && perturbation.target >= edge_count) {
            throw CpmError(ErrorCode::InvalidPerturbation,
                           "edge perturbation target is out of range at index " +
                               std::to_string(index));
        }
        if (!std::isfinite(perturbation.value)) {
            throw CpmError(ErrorCode::InvalidPerturbation,
                           "perturbation value must be finite at index " +
                               std::to_string(index));
        }
        const bool absolute =
            perturbation.type == PerturbationType::NodeDurationSet ||
            perturbation.type == PerturbationType::EdgeDelaySet;
        if (absolute && perturbation.value < 0.0) {
            throw CpmError(ErrorCode::InvalidPerturbation,
                           "absolute perturbation value must be nonnegative at index " +
                               std::to_string(index));
        }
    }
}

inline void detect_duplicate_edges(
    const std::vector<std::uint32_t>& offset,
    const std::vector<std::uint32_t>& to,
    std::uint32_t node_count) {
    std::vector<std::uint32_t> destination_stamp(node_count, 0);
    for (std::uint32_t from = 0; from < node_count; ++from) {
        const std::uint32_t stamp = from + 1U;
        for (std::uint32_t edge = offset[from]; edge < offset[from + 1U];
             ++edge) {
            const std::uint32_t to_node = to[edge];
            if (destination_stamp[to_node] == stamp) {
                throw CpmError(
                    ErrorCode::DuplicateEdge,
                    "duplicate directed edge: (" + std::to_string(from) + ", " +
                        std::to_string(to_node) + ")");
            }
            destination_stamp[to_node] = stamp;
        }
    }
}

inline BatchResult solve_impl(Graph graph,
                               const std::vector<Perturbation>* perturbations) {
    validate_graph(graph);

    const std::uint32_t node_count = graph.node_count;
    const std::uint32_t edge_count =
        static_cast<std::uint32_t>(graph.edge_from.size());
    if (perturbations != nullptr) {
        validate_perturbations(*perturbations, node_count, edge_count);
    }

    const std::size_t candidate_count =
        static_cast<std::size_t>(node_count) + edge_count;
    if (candidate_count > UINT32_MAX) {
        throw CpmError(ErrorCode::TooLarge, "sensitivity graph is too large");
    }

    std::vector<std::uint32_t> offset(node_count + 1U, 0);
    for (std::uint32_t edge = 0; edge < edge_count; ++edge) {
        ++offset[graph.edge_from[edge] + 1U];
    }
    for (std::uint32_t node = 1; node <= node_count; ++node) {
        offset[node] += offset[node - 1U];
    }

    std::vector<std::uint32_t> to(edge_count);
    std::vector<std::uint32_t> cursor(node_count);
    std::vector<double> containment(candidate_count);
    for (std::uint32_t node = 0; node < node_count; ++node) {
        cursor[node] = offset[node];
    }

    std::vector<std::uint32_t> queried_edge_ids;
    if (perturbations != nullptr) {
        queried_edge_ids.reserve(perturbations->size());
        for (const Perturbation& perturbation : *perturbations) {
            if (perturbation.type == PerturbationType::EdgeDelayDelta ||
                perturbation.type == PerturbationType::EdgeDelaySet) {
                queried_edge_ids.push_back(perturbation.target);
            }
        }
        std::sort(queried_edge_ids.begin(), queried_edge_ids.end());
        queried_edge_ids.erase(
            std::unique(queried_edge_ids.begin(), queried_edge_ids.end()),
            queried_edge_ids.end());
    }
    std::vector<std::uint32_t> queried_edge_csr(queried_edge_ids.size());
    std::size_t queried_edge_pointer = 0;

    for (std::uint32_t edge = 0; edge < edge_count; ++edge) {
        const std::uint32_t from = graph.edge_from[edge];
        const std::uint32_t csr_edge = cursor[from]++;
        to[csr_edge] = graph.edge_to[edge];
        containment[csr_edge] = graph.edge_delay[edge];
        if (queried_edge_pointer < queried_edge_ids.size() &&
            queried_edge_ids[queried_edge_pointer] == edge) {
            queried_edge_csr[queried_edge_pointer] = csr_edge;
            ++queried_edge_pointer;
        }
    }
    std::vector<std::uint32_t>().swap(cursor);
    detect_duplicate_edges(offset, to, node_count);
    std::vector<std::uint32_t>().swap(graph.edge_to);

    std::vector<std::uint32_t> indegree(node_count, 0);
    for (std::uint32_t edge = 0; edge < edge_count; ++edge) {
        ++indegree[to[edge]];
    }
    std::vector<std::uint32_t> order;
    order.reserve(node_count);
    for (std::uint32_t node = 0; node < node_count; ++node) {
        if (indegree[node] == 0) order.push_back(node);
    }
    for (std::size_t head = 0; head < order.size(); ++head) {
        const std::uint32_t node = order[head];
        for (std::uint32_t edge = offset[node]; edge < offset[node + 1U];
             ++edge) {
            const std::uint32_t successor = to[edge];
            if (--indegree[successor] == 0) order.push_back(successor);
        }
    }
    if (order.size() != node_count) {
        throw CpmError(ErrorCode::Cycle,
                       "directed dependency graph contains a cycle");
    }
    std::vector<std::uint32_t>().swap(indegree);

    std::vector<std::uint32_t> position(node_count);
    for (std::uint32_t index = 0; index < node_count; ++index) {
        position[order[index]] = index;
    }

    std::vector<Query> queries;
    std::vector<std::uint32_t> query_cuts;
    if (perturbations != nullptr && !perturbations->empty()) {
        queries.reserve(perturbations->size());
        query_cuts.reserve(perturbations->size());
        for (std::uint32_t index = 0; index < perturbations->size(); ++index) {
            const Perturbation& perturbation = (*perturbations)[index];
            const bool is_node =
                perturbation.type == PerturbationType::NodeDurationDelta ||
                perturbation.type == PerturbationType::NodeDurationSet;
            const bool absolute =
                perturbation.type == PerturbationType::NodeDurationSet ||
                perturbation.type == PerturbationType::EdgeDelaySet;

            Query query;
            query.value = perturbation.value;
            query.flags = static_cast<std::uint8_t>(
                (absolute ? 1U : 0U) | (is_node ? 2U : 0U));
            if (is_node) {
                const std::uint32_t node = perturbation.target;
                query.candidate_id = edge_count + node;
                query.cut = 2U * position[node];
                query.owner = node;
                query.base_weight = graph.duration[node];
            } else {
                const std::uint32_t edge = perturbation.target;
                const std::uint32_t from = graph.edge_from[edge];
                const auto mapped = std::lower_bound(
                    queried_edge_ids.begin(), queried_edge_ids.end(), edge);
                query.candidate_id =
                    queried_edge_csr[static_cast<std::size_t>(
                        mapped - queried_edge_ids.begin())];
                query.cut = 2U * position[from] + 1U;
                query.owner = from;
                query.base_weight = graph.edge_delay[edge];
            }
            queries.push_back(query);
            query_cuts.push_back(query.cut);
        }

        std::sort(query_cuts.begin(), query_cuts.end());
        query_cuts.erase(std::unique(query_cuts.begin(), query_cuts.end()),
                         query_cuts.end());
        for (Query& query : queries) {
            query.leaf = static_cast<std::uint32_t>(
                std::lower_bound(query_cuts.begin(), query_cuts.end(),
                                 query.cut) -
                query_cuts.begin());
        }
    }

    std::vector<double> duration = std::move(graph.duration);
    graph = Graph{};
    std::vector<std::uint32_t>().swap(queried_edge_ids);
    std::vector<std::uint32_t>().swap(queried_edge_csr);

    std::vector<long double> earliest_start(node_count, 0.0L);
    std::vector<long double> best_from_start(node_count, 0.0L);
    long double project_duration_ld = 0.0L;

    for (std::uint32_t node : order) {
        const long double earliest_finish =
            earliest_start[node] + static_cast<long double>(duration[node]);
        project_duration_ld = std::max(project_duration_ld, earliest_finish);
        for (std::uint32_t edge = offset[node]; edge < offset[node + 1U];
             ++edge) {
            const std::uint32_t successor = to[edge];
            const long double candidate =
                earliest_finish + static_cast<long double>(containment[edge]);
            earliest_start[successor] =
                std::max(earliest_start[successor], candidate);
        }
    }

    BatchResult result;
    result.timing.makespan = static_cast<double>(project_duration_ld);
    result.timing.earliest_start.resize(node_count);
    result.timing.latest_start.resize(node_count);
    result.timing.total_float.resize(node_count);
    result.timing.free_float.resize(node_count);
    result.timing.critical.assign(node_count, 0U);

    for (std::size_t reverse_index = node_count; reverse_index-- > 0;) {
        const std::uint32_t node = order[reverse_index];
        const long double earliest_finish =
            earliest_start[node] + static_cast<long double>(duration[node]);
        long double best_future = 0.0L;
        long double free_float =
            std::numeric_limits<long double>::infinity();

        for (std::uint32_t edge = offset[node]; edge < offset[node + 1U];
             ++edge) {
            const double original_delay = containment[edge];
            const std::uint32_t successor = to[edge];
            const long double suffix_candidate =
                static_cast<long double>(original_delay) +
                best_from_start[successor];
            best_future = std::max(best_future, suffix_candidate);

            const long double free_candidate =
                earliest_start[successor] -
                static_cast<long double>(original_delay) - earliest_finish;
            free_float = std::min(free_float, free_candidate);

            const long double containing_edge =
                earliest_finish +
                static_cast<long double>(original_delay) +
                best_from_start[successor];
            containment[edge] = static_cast<double>(containing_edge);
        }

        best_from_start[node] =
            static_cast<long double>(duration[node]) + best_future;
        containment[edge_count + node] =
            static_cast<double>(earliest_start[node] +
                                best_from_start[node]);

        const long double latest_start =
            project_duration_ld - best_from_start[node];
        long double total_slack = latest_start - earliest_start[node];
        if (total_slack < 0.0L) total_slack = 0.0L;

        double earliest_output = static_cast<double>(earliest_start[node]);
        double latest_output = static_cast<double>(latest_start);
        double slack_output = static_cast<double>(total_slack);
        if (!std::isfinite(slack_output) || slack_output < 0.0) {
            slack_output = 0.0;
        }
        if (latest_output < earliest_output) latest_output = earliest_output;

        result.timing.earliest_start[node] = earliest_output;
        result.timing.latest_start[node] = latest_output;
        result.timing.total_float[node] = slack_output;
        result.timing.critical[node] = (slack_output == 0.0 ? 1U : 0U);

        if (offset[node] == offset[node + 1U]) {
            free_float = project_duration_ld - earliest_finish;
        }
        if (free_float < 0.0L) free_float = 0.0L;
        double free_output = static_cast<double>(free_float);
        if (!std::isfinite(free_output) || free_output < 0.0) free_output = 0.0;
        result.timing.free_float[node] = free_output;
    }

    if (perturbations == nullptr || perturbations->empty()) {
        return result;
    }

    result.effects.resize(queries.size());
    std::vector<std::size_t> slow_indices;
    std::vector<Query> slow_queries;
    slow_indices.reserve(queries.size());
    slow_queries.reserve(queries.size());

    for (std::size_t index = 0; index < queries.size(); ++index) {
        const Query& query = queries[index];
        const long double change = (query.flags & 1U) != 0
            ? static_cast<long double>(query.value) -
                  static_cast<long double>(query.base_weight)
            : static_cast<long double>(query.value);
        if (std::isfinite(change) && change >= 0.0L) {
            const long double affected_duration =
                static_cast<long double>(containment[query.candidate_id]) +
                change;
            const long double new_duration =
                std::max(project_duration_ld, affected_duration);
            PerturbationResult& effect = result.effects[index];
            effect.new_makespan = static_cast<double>(new_duration);
            effect.increment = effect.new_makespan - result.timing.makespan;
            if (!std::isfinite(effect.new_makespan)) {
                throw CpmError(ErrorCode::InvalidPerturbation,
                               "perturbation produced a non-finite project duration");
            }
        } else {
            slow_indices.push_back(index);
            slow_queries.push_back(query);
        }
    }

    if (slow_queries.empty()) {
        return result;
    }

    std::vector<std::uint32_t> slow_cuts;
    slow_cuts.reserve(slow_queries.size());
    for (const Query& query : slow_queries) slow_cuts.push_back(query.cut);
    std::sort(slow_cuts.begin(), slow_cuts.end());
    slow_cuts.erase(std::unique(slow_cuts.begin(), slow_cuts.end()),
                   slow_cuts.end());
    for (Query& query : slow_queries) {
        query.leaf = static_cast<std::uint32_t>(
            std::lower_bound(slow_cuts.begin(), slow_cuts.end(), query.cut) -
            slow_cuts.begin());
    }
    std::vector<Query>().swap(queries);

    std::vector<double> prefix_finish(node_count);
    std::vector<double> suffix_start(node_count);
    long double prefix_max = 0.0L;
    for (std::uint32_t index = 0; index < node_count; ++index) {
        const std::uint32_t node = order[index];
        prefix_max = std::max(
            prefix_max,
            earliest_start[node] + static_cast<long double>(duration[node]));
        prefix_finish[index] = static_cast<double>(prefix_max);
    }
    long double suffix_max = 0.0L;
    for (std::size_t index = node_count; index-- > 0;) {
        const std::uint32_t node = order[index];
        suffix_max = std::max(suffix_max, best_from_start[node]);
        suffix_start[index] = static_cast<double>(suffix_max);
    }

    for (Query& query : slow_queries) {
        const std::uint32_t order_index = query.cut >> 1;
        const bool is_node = (query.flags & 2U) != 0;
        double side_best = 0.0;
        if (is_node) {
            if (order_index > 0U) {
                side_best = prefix_finish[order_index - 1U];
            }
            side_best = std::max(
                side_best,
                static_cast<double>(earliest_start[query.owner]));
        } else {
            side_best = prefix_finish[order_index];
        }
        if (is_node) {
            const long double future_from_finish =
                best_from_start[query.owner] -
                static_cast<long double>(duration[query.owner]);
            side_best = std::max(side_best,
                                 static_cast<double>(future_from_finish));
        }
        if (order_index + 1U < node_count) {
            side_best = std::max(side_best, suffix_start[order_index + 1U]);
        }
        query.side_best = side_best;
    }

    std::vector<long double>().swap(earliest_start);
    std::vector<long double>().swap(best_from_start);
    std::vector<double>().swap(prefix_finish);
    std::vector<double>().swap(suffix_start);
    std::vector<double>().swap(duration);
    std::vector<std::uint32_t>().swap(order);

    const std::uint32_t query_leaf_count =
        static_cast<std::uint32_t>(slow_cuts.size());
    const std::uint32_t event_count = 2U * node_count;
    std::vector<std::int32_t> previous_leaf(event_count, -1);
    std::vector<std::int32_t> next_leaf(
        event_count + 1U, static_cast<std::int32_t>(query_leaf_count));
    {
        std::vector<std::int32_t> marker(event_count, -1);
        for (std::uint32_t leaf = 0; leaf < query_leaf_count; ++leaf) {
            marker[slow_cuts[leaf]] = static_cast<std::int32_t>(leaf);
        }
        std::int32_t last = -1;
        for (std::uint32_t position_index = 0;
             position_index < event_count; ++position_index) {
            if (marker[position_index] != -1) {
                last = marker[position_index];
            }
            previous_leaf[position_index] = last;
        }
        std::int32_t next = static_cast<std::int32_t>(query_leaf_count);
        for (std::size_t position_index = event_count; position_index-- > 0;) {
            if (marker[position_index] != -1) {
                next = marker[position_index];
            }
            next_leaf[position_index] = next;
        }
    }
    std::vector<std::uint32_t>().swap(slow_cuts);
    std::vector<std::uint32_t>().swap(query_cuts);

    std::vector<Candidate> candidates;
    candidates.reserve(std::min<std::size_t>(
        candidate_count,
        static_cast<std::size_t>(queries.size()) * 16U + 64U));

    for (std::uint32_t from = 0; from < node_count; ++from) {
        const std::uint32_t left_cut = 2U * position[from] + 1U;
        const std::int32_t leaf_left = next_leaf[left_cut];
        for (std::uint32_t edge = offset[from]; edge < offset[from + 1U];
             ++edge) {
            const std::uint32_t to_node = to[edge];
            const std::uint32_t right_cut = 2U * position[to_node] - 1U;
            const std::int32_t leaf_right = previous_leaf[right_cut];
            if (leaf_left <= leaf_right) {
                candidates.push_back(
                    Candidate{edge, leaf_left, leaf_right});
            }
        }
    }

    for (std::uint32_t node = 0; node < node_count; ++node) {
        const std::uint32_t cut = 2U * position[node];
        const std::int32_t leaf_left = next_leaf[cut];
        const std::int32_t leaf_right = previous_leaf[cut];
        if (leaf_left <= leaf_right) {
            candidates.push_back(
                Candidate{edge_count + node, leaf_left, leaf_right});
        }
    }

    std::vector<std::uint32_t>().swap(position);
    std::vector<std::uint32_t>().swap(to);
    std::vector<std::uint32_t>().swap(offset);
    std::vector<std::int32_t>().swap(previous_leaf);
    std::vector<std::int32_t>().swap(next_leaf);

    std::vector<std::uint32_t> candidate_order(candidates.size());
    for (std::uint32_t index = 0; index < candidate_order.size(); ++index) {
        candidate_order[index] = index;
    }
    radix_sort_candidate_order_descending(candidate_order, candidates,
                                          containment);

    std::vector<double> top1_value(query_leaf_count,
                                   -std::numeric_limits<double>::infinity());
    std::vector<double> top2_value(query_leaf_count,
                                   -std::numeric_limits<double>::infinity());
    std::vector<std::uint32_t> top1_id(query_leaf_count, kNoEdge);
    std::vector<std::uint32_t> top2_id(query_leaf_count, kNoEdge);
    std::vector<std::uint8_t> slots(query_leaf_count, 0);
    std::vector<std::int32_t> dsu_parent(query_leaf_count + 1U);
    for (std::uint32_t leaf = 0; leaf <= query_leaf_count; ++leaf) {
        dsu_parent[leaf] = static_cast<std::int32_t>(leaf);
    }

    auto find_next_available = [&](std::int32_t start) -> std::int32_t {
        std::int32_t root = start;
        while (dsu_parent[root] != root) {
            dsu_parent[root] = dsu_parent[dsu_parent[root]];
            root = dsu_parent[root];
        }
        return root;
    };

    for (std::uint32_t candidate_index : candidate_order) {
        const Candidate& candidate = candidates[candidate_index];
        const std::int32_t range_left = candidate.leaf_left;
        const std::int32_t range_right = candidate.leaf_right;
        if (range_left > range_right) continue;

        std::int32_t leaf = find_next_available(range_left);
        while (leaf <= range_right) {
            const double value = containment[candidate.candidate_id];
            if (slots[leaf] == 0) {
                top1_value[leaf] = value;
                top1_id[leaf] = candidate.candidate_id;
                slots[leaf] = 1;
            } else if (slots[leaf] == 1) {
                top2_value[leaf] = value;
                top2_id[leaf] = candidate.candidate_id;
                slots[leaf] = 2;
                dsu_parent[leaf] = find_next_available(leaf + 1);
            }
            leaf = find_next_available(leaf + 1);
        }
    }

    for (std::size_t slow_index = 0; slow_index < slow_queries.size();
         ++slow_index) {
        const Query& query = slow_queries[slow_index];
        const std::uint32_t leaf = query.leaf;
        double avoiding_best = query.side_best;
        if (top1_id[leaf] != query.candidate_id) {
            avoiding_best = std::max(avoiding_best, top1_value[leaf]);
        } else {
            avoiding_best = std::max(avoiding_best, top2_value[leaf]);
        }

        const double contained_base = containment[query.candidate_id];
        const bool absolute = (query.flags & 1U) != 0;
        const long double contained_after = absolute
            ? static_cast<long double>(contained_base) -
                  static_cast<long double>(query.base_weight) +
                  static_cast<long double>(query.value)
            : static_cast<long double>(contained_base) +
                  static_cast<long double>(query.value);
        const long double new_duration =
            std::max(static_cast<long double>(avoiding_best),
                     contained_after);

        PerturbationResult& effect =
            result.effects[slow_indices[slow_index]];
        effect.new_makespan = static_cast<double>(new_duration);
        effect.increment = effect.new_makespan - result.timing.makespan;
        if (!std::isfinite(effect.new_makespan)) {
            throw CpmError(ErrorCode::InvalidPerturbation,
                           "perturbation produced a non-finite project duration");
        }
    }

    return result;
}

} // namespace detail

inline Timing analyze(Graph graph) {
    return detail::solve_impl(std::move(graph), nullptr).timing;
}

inline BatchResult solve_batch(Graph graph,
                               const std::vector<Perturbation>& perturbations) {
    return detail::solve_impl(std::move(graph), &perturbations);
}

} // namespace cpm
