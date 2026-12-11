#include "poset_cover/poset_cover.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

using poset_cover::Status;
using poset_cover::solve;

namespace {

using Edge = std::pair<int, int>;

#define CHECK(condition)                                                                          \
    do {                                                                                         \
        if (!(condition)) {                                                                      \
            std::cerr << "check failed: " #condition << " at " << __FILE__ << ':' << __LINE__    \
                      << '\n';                                                                   \
            std::abort();                                                                        \
        }                                                                                        \
    } while (false)

std::vector<std::vector<int>> build_adjacency(int n, const std::vector<Edge>& edges) {
    std::vector<std::vector<int>> graph(static_cast<std::size_t>(n));
    for (const auto& [from, to] : edges) {
        graph[static_cast<std::size_t>(from)].push_back(to);
    }
    return graph;
}

bool reaches(const std::vector<std::vector<int>>& graph, int from, int to) {
    if (from == to) {
        return true;
    }

    std::vector<char> seen(graph.size(), false);
    std::vector<int> stack{from};
    seen[static_cast<std::size_t>(from)] = true;

    while (!stack.empty()) {
        int vertex = stack.back();
        stack.pop_back();
        for (int next : graph[static_cast<std::size_t>(vertex)]) {
            if (next == to) {
                return true;
            }
            if (!seen[static_cast<std::size_t>(next)]) {
                seen[static_cast<std::size_t>(next)] = true;
                stack.push_back(next);
            }
        }
    }
    return false;
}

int naive_minimum_chain_count(int n, const std::vector<Edge>& edges) {
    CHECK(n <= 64);
    std::vector<std::uint64_t> reach(static_cast<std::size_t>(n), 0);

    for (const auto& [from, to] : edges) {
        reach[static_cast<std::size_t>(from)] |= 1ULL << static_cast<unsigned>(to);
    }

    for (int middle = 0; middle < n; ++middle) {
        std::uint64_t through_middle = reach[static_cast<std::size_t>(middle)];
        for (int from = 0; from < n; ++from) {
            if ((reach[static_cast<std::size_t>(from)] >> middle) & 1ULL) {
                reach[static_cast<std::size_t>(from)] |= through_middle;
            }
        }
    }

    std::vector<int> match_right(static_cast<std::size_t>(n), -1);

    auto augment = [&](auto&& self, int left, std::vector<char>& seen) -> bool {
        for (int right = 0; right < n; ++right) {
            if (!((reach[static_cast<std::size_t>(left)] >> right) & 1ULL) ||
                seen[static_cast<std::size_t>(right)]) {
                continue;
            }

            seen[static_cast<std::size_t>(right)] = true;
            if (match_right[static_cast<std::size_t>(right)] == -1 ||
                self(self, match_right[static_cast<std::size_t>(right)], seen)) {
                match_right[static_cast<std::size_t>(right)] = left;
                return true;
            }
        }
        return false;
    };

    int matching = 0;
    for (int left = 0; left < n; ++left) {
        std::vector<char> seen(static_cast<std::size_t>(n), false);
        if (augment(augment, left, seen)) {
            ++matching;
        }
    }

    return n - matching;
}

void validate_result(int n, const std::vector<Edge>& edges, const poset_cover::Result& result) {
    CHECK(result.status == Status::Success);

    std::vector<char> covered(static_cast<std::size_t>(n), false);
    for (const auto& chain : result.chains) {
        CHECK(!chain.empty());
        for (int vertex : chain) {
            CHECK(vertex >= 0 && vertex < n);
            CHECK(!covered[static_cast<std::size_t>(vertex)]);
            covered[static_cast<std::size_t>(vertex)] = true;
        }
        for (std::size_t index = 1; index < chain.size(); ++index) {
            CHECK(reaches(build_adjacency(n, edges), chain[index - 1], chain[index]));
        }
    }

    for (char is_covered : covered) {
        CHECK(is_covered);
    }

    std::vector<char> in_antichain(static_cast<std::size_t>(n), false);
    for (int vertex : result.antichain) {
        CHECK(vertex >= 0 && vertex < n);
        CHECK(!in_antichain[static_cast<std::size_t>(vertex)]);
        in_antichain[static_cast<std::size_t>(vertex)] = true;
    }

    auto graph = build_adjacency(n, edges);
    for (int left = 0; left < n; ++left) {
        if (!in_antichain[static_cast<std::size_t>(left)]) {
            continue;
        }
        for (int right = left + 1; right < n; ++right) {
            if (in_antichain[static_cast<std::size_t>(right)]) {
                if (reaches(graph, left, right) || reaches(graph, right, left)) {
                    std::ostringstream message;
                    message << "invalid antichain n=" << n << " edges={";
                    for (const Edge& edge : edges) {
                        message << '(' << edge.first << ',' << edge.second << ')';
                    }
                    message << "} antichain={";
                    for (int vertex : result.antichain) {
                        message << vertex << ',';
                    }
                    message << "} comparable=" << left << ',' << right;
                    std::cerr << message.str() << '\n';
                    std::abort();
                }
            }
        }
    }

    CHECK(result.chains.size() == result.antichain.size());
}

void test_error_cases() {
    CHECK(solve(1, {{-1, 0}}).status == Status::InvalidVertex);
    CHECK(solve(1, {{0, -1}}).status == Status::InvalidVertex);
    CHECK(solve(1, {{1, 0}}).status == Status::InvalidVertex);
    CHECK(solve(1, {{0, 1}}).status == Status::InvalidVertex);
    CHECK(solve(3, {{0, 1}, {1, 2}, {2, 0}}).status == Status::CyclicGraph);
    CHECK(solve(3, {{0, 0}}).status == Status::CyclicGraph);
    CHECK(solve(0, {}).status == Status::Success);
}

void test_degenerate_cases() {
    {
        auto result = solve(0, {});
        CHECK(result.chains.empty());
        CHECK(result.antichain.empty());
    }

    {
        std::vector<Edge> edges;
        auto result = solve(7, edges);
        validate_result(7, edges, result);
        CHECK(result.chains.size() == 7);
        CHECK(result.antichain.size() == 7);
    }

    {
        std::vector<Edge> edges;
        for (int vertex = 0; vertex < 997; ++vertex) {
            edges.push_back({vertex, vertex + 1});
        }
        auto result = solve(998, edges);
        validate_result(998, edges, result);
        CHECK(result.chains.size() == 1);
        CHECK(result.antichain.size() == 1);
        CHECK(result.chains.front().size() == 998);
    }

    {
        std::vector<Edge> edges;
        for (int index = 0; index < 10; ++index) {
            edges.push_back({1, 2});
            edges.push_back({2, 3});
        }
        auto result = solve(4, edges);
        validate_result(4, edges, result);
        CHECK(result.chains.size() == 2);
    }

    {
        std::vector<Edge> edges{{0, 2}, {1, 2}, {2, 3}, {2, 4}};
        auto result = solve(5, edges);
        validate_result(5, edges, result);
        CHECK(result.chains.size() == 2);
        CHECK(result.antichain.size() == 2);
        CHECK(naive_minimum_chain_count(5, edges) == 2);
    }
}

void test_random_against_reference() {
    std::mt19937 generator(20261212);

    for (int trial = 0; trial < 300; ++trial) {
        int n = 1 + static_cast<int>(generator() % 24);
        double probability = 0.05 + static_cast<double>(generator() % 40) / 100.0;
        std::bernoulli_distribution include_edge(probability);
        std::vector<Edge> edges;

        for (int from = 0; from < n; ++from) {
            for (int to = from + 1; to < n; ++to) {
                if (include_edge(generator)) {
                    edges.push_back({from, to});
                }
            }
        }

        auto result = solve(n, edges);
        validate_result(n, edges, result);
        CHECK(static_cast<int>(result.chains.size()) == naive_minimum_chain_count(n, edges));
    }
}

void test_disconnected_mixed_components() {
    std::vector<Edge> edges{
        {0, 1}, {1, 2},
        {4, 5}, {6, 5},
        {8, 9}, {9, 10}, {8, 10},
    };
    auto result = solve(12, edges);
    validate_result(12, edges, result);
    CHECK(static_cast<int>(result.chains.size()) == naive_minimum_chain_count(12, edges));
}

std::vector<Edge> make_sparse_dag(int n, int target_edges, std::uint64_t seed) {
    std::mt19937_64 generator(seed);
    std::vector<Edge> edges;
    edges.reserve(static_cast<std::size_t>(target_edges));

    for (int index = 1; index < n; ++index) {
        int from = static_cast<int>(generator() % static_cast<std::uint64_t>(index));
        edges.push_back({from, index});
    }

    while (static_cast<int>(edges.size()) < target_edges) {
        int from = static_cast<int>(generator() % static_cast<std::uint64_t>(n));
        int to = static_cast<int>(generator() % static_cast<std::uint64_t>(n));
        if (from < to) {
            edges.push_back({from, to});
        }
    }

    return edges;
}

void benchmark() {
    int n = 100000;
    int edge_target = 1000000;
    if (const char* size_text = std::getenv("POSET_BENCH_N")) {
        n = std::stoi(size_text);
        edge_target = n * 10;
    }
    if (const char* edge_text = std::getenv("POSET_BENCH_M")) {
        edge_target = std::stoi(edge_text);
    }
    std::vector<Edge> edges;
    if (std::getenv("POSET_BENCH_CHAIN")) {
        edges.reserve(static_cast<std::size_t>(n - 1));
        for (int vertex = 1; vertex < n; ++vertex) {
            edges.push_back({vertex - 1, vertex});
        }
    } else {
        edges = make_sparse_dag(n, edge_target, 42);
    }

    auto start = std::chrono::steady_clock::now();
    auto result = solve(n, edges);
    auto end = std::chrono::steady_clock::now();

    if (std::getenv("POSET_BENCH_VALIDATE")) {
        validate_result(n, edges, result);
    }
    double milliseconds = std::chrono::duration<double, std::milli>(end - start).count();
    std::cout << "benchmark n=" << n
              << " edges=" << edges.size()
              << " chains=" << result.chains.size()
              << " antichain=" << result.antichain.size()
              << " time_ms=" << milliseconds << '\n';
}

} // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::string{argv[1]} == "benchmark") {
        benchmark();
        return 0;
    }

    test_error_cases();
    test_degenerate_cases();
    test_random_against_reference();
    test_disconnected_mixed_components();
    std::cout << "all poset_cover tests passed\n";
    return 0;
}
