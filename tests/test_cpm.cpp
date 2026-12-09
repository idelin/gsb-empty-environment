#include "cpm/cpm.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <random>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const std::string& message) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "CHECK FAILED: %s\n", message.c_str());
    }
}

bool nearly_equal(double actual, long double expected, double relative_tolerance) {
    const long double scale = std::max(1.0L, std::fabsl(expected));
    const long double error = std::fabsl(static_cast<long double>(actual) - expected);
    return error <= static_cast<long double>(relative_tolerance) * scale + 1e-12L;
}

cpm::Graph make_random_graph(std::uint32_t seed, std::uint32_t node_count,
                             std::uint32_t edge_count) {
    std::mt19937_64 rng(seed);
    cpm::Graph graph;
    graph.node_count = node_count;
    graph.duration.resize(node_count);
    for (std::uint32_t node = 0; node < node_count; ++node) {
        graph.duration[node] = static_cast<double>(rng() % 1000) / 100.0;
        if (node % 37 == 0) graph.duration[node] *= 1.0e6;
        if (node % 53 == 0) graph.duration[node] *= 1.0e-6;
    }

    std::vector<std::uint64_t> used;
    used.reserve(edge_count);
    std::uniform_int_distribution<std::uint32_t> id_dist(0, node_count - 1);
    std::uniform_real_distribution<double> weight_dist(0.0, 8.0);

    for (std::uint32_t edge = 0; edge < edge_count; ++edge) {
        std::uint32_t from = id_dist(rng);
        std::uint32_t to = id_dist(rng);
        if (from == to) to = (to + 1) % node_count;
        if (from > to) std::swap(from, to);
        const std::uint64_t key =
            (static_cast<std::uint64_t>(from) << 32) | to;
        if (std::find(used.begin(), used.end(), key) != used.end()) {
            --edge;
            continue;
        }
        used.push_back(key);
        graph.edge_from.push_back(from);
        graph.edge_to.push_back(to);
        graph.edge_delay.push_back(weight_dist(rng));
    }
    return graph;
}

long double brute_makespan(const cpm::Graph& graph) {
    const std::uint32_t n = graph.node_count;
    const std::uint32_t vertices = 2 * n;
    std::vector<std::vector<std::pair<std::uint32_t, double>>> adj(vertices);
    std::vector<std::uint32_t> indegree(vertices, 0);

    for (std::uint32_t node = 0; node < n; ++node) {
        adj[2 * node].push_back({2 * node + 1, graph.duration[node]});
        ++indegree[2 * node + 1];
    }
    for (std::uint32_t edge = 0; edge < graph.edge_from.size(); ++edge) {
        const std::uint32_t from = 2 * graph.edge_from[edge] + 1;
        const std::uint32_t to = 2 * graph.edge_to[edge];
        adj[from].push_back({to, graph.edge_delay[edge]});
        ++indegree[to];
    }

    std::vector<std::uint32_t> order;
    order.reserve(vertices);
    for (std::uint32_t vertex = 0; vertex < vertices; ++vertex) {
        if (indegree[vertex] == 0) order.push_back(vertex);
    }
    for (std::size_t head = 0; head < order.size(); ++head) {
        const std::uint32_t vertex = order[head];
        for (const auto& [successor, weight] : adj[vertex]) {
            (void)weight;
            if (--indegree[successor] == 0) order.push_back(successor);
        }
    }

    std::vector<long double> distance(vertices, 0.0L);
    for (std::uint32_t vertex : order) {
        for (const auto& [successor, weight] : adj[vertex]) {
            distance[successor] = std::max(
                distance[successor],
                distance[vertex] + static_cast<long double>(weight));
        }
    }
    long double result = 0.0L;
    for (long double value : distance) result = std::max(result, value);
    return result;
}

void test_random_timing_and_perturbations() {
    const cpm::Graph graph = make_random_graph(20261210, 42, 130);
    const cpm::Timing timing = cpm::analyze(graph);
    const long double expected_duration = brute_makespan(graph);
    const long double base_expected_duration = expected_duration;
    check(nearly_equal(timing.makespan, expected_duration, 1e-12),
          "random graph makespan matches brute force");
    check(timing.earliest_start.size() == graph.node_count,
          "earliest_start size");
    check(timing.latest_start.size() == graph.node_count,
          "latest_start size");
    check(timing.total_float.size() == graph.node_count,
          "total_float size");
    check(timing.free_float.size() == graph.node_count,
          "free_float size");

    for (std::uint32_t node = 0; node < graph.node_count; ++node) {
        check(timing.total_float[node] >= 0.0, "total slack is nonnegative");
        check(timing.free_float[node] >= 0.0, "free slack is nonnegative");
        check(timing.latest_start[node] + 1e-9 >= timing.earliest_start[node],
              "latest start is not before earliest start");
    }

    std::mt19937_64 rng(99173);
    std::vector<cpm::Perturbation> perturbations;
    perturbations.reserve(250);
    for (std::uint32_t index = 0; index < 250; ++index) {
        const std::uint32_t kind = static_cast<std::uint32_t>(rng() % 4);
        const double value = static_cast<double>(rng() % 2000) / 100.0 - 5.0;
        if (kind == 0) {
            perturbations.push_back(
                cpm::Perturbation::node_delta(static_cast<std::uint32_t>(
                    rng() % graph.node_count), value));
        } else if (kind == 1) {
            perturbations.push_back(
                cpm::Perturbation::edge_delta(static_cast<std::uint32_t>(
                    rng() % graph.edge_from.size()), value));
        } else if (kind == 2) {
            perturbations.push_back(cpm::Perturbation::node_set(
                static_cast<std::uint32_t>(rng() % graph.node_count),
                std::max(0.0, value + 5.0)));
        } else {
            perturbations.push_back(cpm::Perturbation::edge_set(
                static_cast<std::uint32_t>(rng() % graph.edge_from.size()),
                std::max(0.0, value + 5.0)));
        }
    }

    const cpm::BatchResult batch = cpm::solve_batch(graph, perturbations);
    check(batch.effects.size() == perturbations.size(),
          "perturbation result count");

    for (std::size_t index = 0; index < perturbations.size(); ++index) {
        cpm::Graph modified = graph;
        const cpm::Perturbation& perturbation = perturbations[index];
        switch (perturbation.type) {
            case cpm::PerturbationType::NodeDurationDelta:
                modified.duration[perturbation.target] += perturbation.value;
                break;
            case cpm::PerturbationType::EdgeDelayDelta:
                modified.edge_delay[perturbation.target] += perturbation.value;
                break;
            case cpm::PerturbationType::NodeDurationSet:
                modified.duration[perturbation.target] = perturbation.value;
                break;
            case cpm::PerturbationType::EdgeDelaySet:
                modified.edge_delay[perturbation.target] = perturbation.value;
                break;
        }
        const long double expected = brute_makespan(modified);
        const double actual = batch.effects[index].new_makespan;
        if (!nearly_equal(actual, expected, 1e-12)) {
            std::fprintf(stderr,
                         "MISMATCH p=%zu type=%d target=%u value=%.17g "
                         "actual=%.17g expected=%.17g base=%.17g\n",
                         index, static_cast<int>(perturbation.type),
                         perturbation.target, perturbation.value, actual,
                         static_cast<double>(expected), timing.makespan);
        }
        check(nearly_equal(actual, expected, 1e-12),
              "perturbation " + std::to_string(index) +
                  " matches independent recomputation");
        const long double expected_increment =
            expected - base_expected_duration;
        const long double increment_error =
            std::fabsl(static_cast<long double>(batch.effects[index].increment) -
                       expected_increment);
        const long double increment_tolerance =
            1e-10L * std::max(1.0L, std::fabsl(expected_increment)) + 1e-9L;
        if (increment_error > increment_tolerance) {
            std::fprintf(stderr,
                         "INC MISMATCH p=%zu actual=%.17g expected=%.17g\n",
                         index, batch.effects[index].increment,
                         static_cast<double>(expected_increment));
        }
        check(increment_error <= increment_tolerance,
              "perturbation increment matches recomputation");
    }
}

void test_error_inputs() {
    auto expect_error = [](cpm::Graph graph,
                           const std::vector<cpm::Perturbation>* perturbations,
                           cpm::ErrorCode expected_code) {
        bool caught = false;
        cpm::ErrorCode code = cpm::ErrorCode::Ok;
        try {
            if (perturbations == nullptr) {
                (void)cpm::analyze(std::move(graph));
            } else {
                (void)cpm::solve_batch(std::move(graph), *perturbations);
            }
        } catch (const cpm::CpmError& error) {
            caught = true;
            code = error.code;
        } catch (const std::exception&) {
            caught = true;
        }
        check(caught && code == expected_code,
              std::string("expected CpmError code ") +
                  std::to_string(static_cast<int>(expected_code)));
    };

    cpm::Graph cycle;
    cycle.node_count = 2;
    cycle.duration = {1.0, 1.0};
    cycle.edge_from = {0, 1};
    cycle.edge_to = {1, 0};
    cycle.edge_delay = {0.0, 0.0};
    expect_error(cycle, nullptr, cpm::ErrorCode::Cycle);

    cpm::Graph negative_duration;
    negative_duration.node_count = 1;
    negative_duration.duration = {-1.0};
    expect_error(negative_duration, nullptr,
                 cpm::ErrorCode::InvalidDuration);

    cpm::Graph negative_delay;
    negative_delay.node_count = 2;
    negative_delay.duration = {1.0, 1.0};
    negative_delay.edge_from = {0};
    negative_delay.edge_to = {1};
    negative_delay.edge_delay = {-0.25};
    expect_error(negative_delay, nullptr, cpm::ErrorCode::InvalidDelay);

    cpm::Graph bad_index;
    bad_index.node_count = 2;
    bad_index.duration = {1.0, 1.0};
    bad_index.edge_from = {0};
    bad_index.edge_to = {2};
    bad_index.edge_delay = {1.0};
    expect_error(bad_index, nullptr, cpm::ErrorCode::InvalidEdgeIndex);

    cpm::Graph duplicate;
    duplicate.node_count = 3;
    duplicate.duration = {1.0, 1.0, 1.0};
    duplicate.edge_from = {0, 0};
    duplicate.edge_to = {1, 1};
    duplicate.edge_delay = {1.0, 2.0};
    expect_error(duplicate, nullptr, cpm::ErrorCode::DuplicateEdge);

    cpm::Graph valid;
    valid.node_count = 2;
    valid.duration = {2.0, 3.0};
    valid.edge_from = {0};
    valid.edge_to = {1};
    valid.edge_delay = {4.0};
    std::vector<cpm::Perturbation> bad_perturbation = {
        cpm::Perturbation::node_delta(2, 1.0)};
    expect_error(valid, &bad_perturbation,
                 cpm::ErrorCode::InvalidPerturbation);

    std::vector<cpm::Perturbation> nan_perturbation = {
        cpm::Perturbation::edge_delta(0, std::numeric_limits<double>::quiet_NaN())};
    expect_error(valid, &nan_perturbation,
                 cpm::ErrorCode::InvalidPerturbation);
}

void test_positive_fast_path() {
    const cpm::Graph graph = make_random_graph(424242, 37, 110);
    const cpm::Timing timing = cpm::analyze(graph);
    std::mt19937_64 rng(7788);
    std::vector<cpm::Perturbation> perturbations;
    perturbations.reserve(180);
    for (std::uint32_t index = 0; index < 180; ++index) {
        if (index % 2 == 0) {
            perturbations.push_back(cpm::Perturbation::node_delta(
                static_cast<std::uint32_t>(rng() % graph.node_count),
                0.001 + static_cast<double>(rng() % 1000) * 0.01));
        } else {
            perturbations.push_back(cpm::Perturbation::edge_delta(
                static_cast<std::uint32_t>(rng() % graph.edge_from.size()),
                0.001 + static_cast<double>(rng() % 1000) * 0.01));
        }
    }

    const cpm::BatchResult batch = cpm::solve_batch(graph, perturbations);
    check(batch.effects.size() == perturbations.size(),
          "positive fast path result count");
    for (std::size_t index = 0; index < perturbations.size(); ++index) {
        cpm::Graph modified = graph;
        const cpm::Perturbation& perturbation = perturbations[index];
        if (perturbation.type == cpm::PerturbationType::NodeDurationDelta) {
            modified.duration[perturbation.target] += perturbation.value;
        } else {
            modified.edge_delay[perturbation.target] += perturbation.value;
        }
        const long double expected = brute_makespan(modified);
        check(nearly_equal(batch.effects[index].new_makespan, expected, 1e-12),
              "positive fast path perturbation matches brute force");
        check(batch.effects[index].new_makespan + 1e-9 >= timing.makespan,
              "positive fast path monotonicity");
    }
}

void test_chain_slack_and_sensitivity() {
    constexpr std::uint32_t n = 120000;
    cpm::Graph graph;
    graph.node_count = n;
    graph.duration.resize(n);
    for (std::uint32_t node = 0; node < n; ++node) {
        graph.duration[node] = 1.0;
        if (node == 0) graph.duration[node] = 1.0e12;
        if (node % 1000 == 0) graph.duration[node] = 1.0e-9;
        if (node % 997 == 0) graph.duration[node] = 1.0e3;
    }
    graph.edge_from.reserve(n - 1);
    graph.edge_to.reserve(n - 1);
    graph.edge_delay.reserve(n - 1);
    for (std::uint32_t edge = 0; edge + 1 < n; ++edge) {
        graph.edge_from.push_back(edge);
        graph.edge_to.push_back(edge + 1);
        graph.edge_delay.push_back(edge % 10000 == 0 ? 1.0e-7 : 0.0);
        if (edge % 12345 == 0) graph.edge_delay.back() = 1.0e2;
    }

    const cpm::Timing timing = cpm::analyze(graph);
    for (std::uint32_t node = 0; node < n; ++node) {
        check(timing.total_float[node] >= 0.0,
              "long chain total slack must not be negative");
        check(timing.free_float[node] >= 0.0,
              "long chain free slack must not be negative");
    }
    check(timing.critical[0] != 0, "dominant chain head is critical");
    check(timing.critical[n - 1] != 0, "chain tail is critical");

    std::vector<cpm::Perturbation> perturbations;
    for (std::uint32_t index = 0; index < 200; ++index) {
        const std::uint32_t node = (index * 7919U) % n;
        perturbations.push_back(cpm::Perturbation::node_delta(node, 1.0));
        const std::uint32_t edge = (index * 104729U) % (n - 1);
        perturbations.push_back(cpm::Perturbation::edge_delta(edge, 2.0));
    }
    const cpm::BatchResult batch = cpm::solve_batch(graph, perturbations);
    check(batch.effects.size() == perturbations.size(),
          "chain perturbation count");
    for (const auto& effect : batch.effects) {
        check(std::isfinite(effect.new_makespan) && effect.new_makespan > 0.0,
              "chain perturbation result finite");
        check(effect.new_makespan >= timing.makespan - 1e-9,
              "positive chain perturbation does not reduce duration");
    }
}

void test_negative_chain_exclusion() {
    cpm::Graph graph;
    graph.node_count = 4;
    graph.duration = {10.0, 10.0, 10.0, 10.0};
    graph.edge_from = {0, 1, 2};
    graph.edge_to = {1, 2, 3};
    graph.edge_delay = {0.0, 0.0, 0.0};

    std::vector<cpm::Perturbation> perturbations = {
        cpm::Perturbation::node_delta(2, -30.0),
        cpm::Perturbation::node_delta(1, -25.0),
        cpm::Perturbation::edge_delta(1, -20.0),
    };
    const cpm::BatchResult batch = cpm::solve_batch(graph, perturbations);
    check(batch.effects.size() == perturbations.size(),
          "negative chain exclusion count");
    for (std::size_t index = 0; index < perturbations.size(); ++index) {
        cpm::Graph modified = graph;
        const cpm::Perturbation& perturbation = perturbations[index];
        if (perturbation.type == cpm::PerturbationType::NodeDurationDelta) {
            modified.duration[perturbation.target] += perturbation.value;
        } else {
            modified.edge_delay[perturbation.target] += perturbation.value;
        }
        const long double expected = brute_makespan(modified);
        const double actual = batch.effects[index].new_makespan;
        if (!nearly_equal(actual, expected, 1e-12)) {
            std::fprintf(stderr,
                         "NEG CHAIN MISMATCH p=%zu actual=%.17g expected=%.17g\n",
                         index, actual, static_cast<double>(expected));
        }
        check(nearly_equal(actual, expected, 1e-12),
              "negative chain perturbation matches brute force");
    }

    // Explicit regression for the third chain node: after a large decrease,
    // the old finish event of the perturbed node is not an avoiding path.
    check(std::abs(batch.effects[0].new_makespan - 20.0) < 1e-10,
          "negative node exclusion uses prefix/suffix bypass rather than old EF");
}

} // namespace

int main() {
    test_random_timing_and_perturbations();
    test_positive_fast_path();
    test_error_inputs();
    test_negative_chain_exclusion();
    test_chain_slack_and_sensitivity();
    if (g_failures == 0) {
        std::printf("all cpm tests passed\n");
        return EXIT_SUCCESS;
    }
    std::fprintf(stderr, "%d cpm test checks failed\n", g_failures);
    return EXIT_FAILURE;
}
