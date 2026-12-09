#include "cohesion/cohesion.hpp"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <iostream>
#include <map>
#include <random>
#include <set>
#include <tuple>
#include <vector>

namespace {

using Edge = std::pair<std::uint32_t, std::uint32_t>;

Edge canonical(std::uint32_t a, std::uint32_t b) {
    return a < b ? Edge{a, b} : Edge{b, a};
}

struct Reference {
    std::vector<std::uint32_t> core;
    std::vector<Edge> edges;
    std::vector<std::uint32_t> edge_support;
    std::vector<std::uint32_t> edge_truss;
    std::vector<cohesion::LevelStats> core_levels;
    std::vector<cohesion::LevelStats> truss_levels;
};

std::vector<cohesion::LevelStats> component_stats_for_cores(
    std::uint32_t n, const std::vector<Edge>& edges,
    const std::vector<std::uint32_t>& core) {
    std::vector<cohesion::LevelStats> out;
    std::uint32_t max_core = *std::max_element(core.begin(), core.end());
    for (std::uint32_t level = 0; level <= max_core; ++level) {
        std::vector<char> active(n, 0);
        for (std::uint32_t v = 0; v < n; ++v) {
            active[v] = core[v] >= level;
        }
        std::vector<std::vector<std::uint32_t>> adj(n);
        std::uint64_t edge_count = 0;
        for (const Edge& edge : edges) {
            if (active[edge.first] && active[edge.second]) {
                adj[edge.first].push_back(edge.second);
                adj[edge.second].push_back(edge.first);
                ++edge_count;
            }
        }
        std::vector<char> seen(n, 0);
        cohesion::LevelStats stats;
        stats.level = level;
        stats.edge_count = edge_count;
        for (std::uint32_t start = 0; start < n; ++start) {
            if (!active[start] || seen[start]) {
                continue;
            }
            ++stats.component_count;
            std::vector<std::uint32_t> stack{start};
            seen[start] = 1;
            std::uint64_t vertices = 0;
            std::uint64_t component_edges = 0;
            while (!stack.empty()) {
                const std::uint32_t u = stack.back();
                stack.pop_back();
                ++vertices;
                component_edges += adj[u].size();
                for (std::uint32_t v : adj[u]) {
                    if (!seen[v]) {
                        seen[v] = 1;
                        stack.push_back(v);
                    }
                }
            }
            stats.vertex_count += vertices;
            component_edges /= 2;
            stats.largest_component_vertices =
                std::max(stats.largest_component_vertices, vertices);
            stats.largest_component_edges =
                std::max(stats.largest_component_edges, component_edges);
        }
        out.push_back(stats);
    }
    return out;
}

std::vector<cohesion::LevelStats> component_stats_for_truss(
    std::uint32_t n, const std::vector<Edge>& edges,
    const std::vector<std::uint32_t>& truss, std::uint32_t max_truss) {
    std::vector<cohesion::LevelStats> out;
    for (std::uint32_t level = 2; level <= max_truss; ++level) {
        std::vector<std::vector<std::uint32_t>> adj(n);
        std::vector<char> active(n, 0);
        std::uint64_t edge_count = 0;
        for (std::size_t i = 0; i < edges.size(); ++i) {
            if (truss[i] >= level) {
                const std::uint32_t a = edges[i].first;
                const std::uint32_t b = edges[i].second;
                active[a] = active[b] = 1;
                adj[a].push_back(b);
                adj[b].push_back(a);
                ++edge_count;
            }
        }
        std::vector<char> seen(n, 0);
        cohesion::LevelStats stats;
        stats.level = level;
        stats.edge_count = edge_count;
        for (std::uint32_t start = 0; start < n; ++start) {
            if (!active[start] || seen[start]) {
                continue;
            }
            ++stats.component_count;
            std::vector<std::uint32_t> stack{start};
            seen[start] = 1;
            std::uint64_t vertices = 0;
            std::uint64_t component_edges = 0;
            while (!stack.empty()) {
                const std::uint32_t u = stack.back();
                stack.pop_back();
                ++vertices;
                component_edges += adj[u].size();
                for (std::uint32_t v : adj[u]) {
                    if (!seen[v]) {
                        seen[v] = 1;
                        stack.push_back(v);
                    }
                }
            }
            stats.vertex_count += vertices;
            component_edges /= 2;
            stats.largest_component_vertices =
                std::max(stats.largest_component_vertices, vertices);
            stats.largest_component_edges =
                std::max(stats.largest_component_edges, component_edges);
        }
        out.push_back(stats);
    }
    return out;
}

Reference brute_force(std::uint32_t n, const std::vector<Edge>& raw_edges) {
    if (n == 0) {
        return Reference{};
    }
    std::set<Edge> unique;
    for (const Edge& edge : raw_edges) {
        if (edge.first != edge.second) {
            unique.insert(canonical(edge.first, edge.second));
        }
    }
    std::vector<Edge> edges(unique.begin(), unique.end());
    std::vector<std::set<std::uint32_t>> adj(n);
    std::map<Edge, std::size_t> index;
    for (std::size_t i = 0; i < edges.size(); ++i) {
        adj[edges[i].first].insert(edges[i].second);
        adj[edges[i].second].insert(edges[i].first);
        index[edges[i]] = i;
    }

    std::vector<std::uint32_t> support(edges.size(), 0);
    for (std::size_t i = 0; i < edges.size(); ++i) {
        const std::uint32_t a = edges[i].first;
        const std::uint32_t b = edges[i].second;
        for (std::uint32_t w = 0; w < n; ++w) {
            if (w != a && w != b && adj[a].count(w) && adj[b].count(w)) {
                ++support[i];
            }
        }
    }
    const std::vector<std::uint32_t> initial_support = support;

    std::vector<std::uint32_t> truss(edges.size(), 0);
    std::vector<char> active(edges.size(), 1);
    for (std::uint32_t threshold = 1;
         threshold <= n + 2; ++threshold) {
        std::vector<std::uint32_t> queue;
        for (std::size_t i = 0; i < edges.size(); ++i) {
            if (active[i] && support[i] < threshold) {
                queue.push_back(static_cast<std::uint32_t>(i));
            }
        }
        while (!queue.empty()) {
            const std::uint32_t e = queue.back();
            queue.pop_back();
            if (!active[e]) {
                continue;
            }
            active[e] = 0;
            truss[e] = threshold + 1;
            const std::uint32_t a = edges[e].first;
            const std::uint32_t b = edges[e].second;
            for (std::uint32_t w = 0; w < n; ++w) {
                if (w == a || w == b || !adj[a].count(w) || !adj[b].count(w)) {
                    continue;
                }
                const std::size_t e1 = index[canonical(a, w)];
                const std::size_t e2 = index[canonical(b, w)];
                if (active[e1] && active[e2]) {
                    --support[e1];
                    --support[e2];
                    if (support[e1] < threshold) {
                        queue.push_back(static_cast<std::uint32_t>(e1));
                    }
                    if (support[e2] < threshold) {
                        queue.push_back(static_cast<std::uint32_t>(e2));
                    }
                }
            }
        }
    }

    std::vector<std::uint32_t> core(n, 0);
    for (std::uint32_t k = 1; k <= n; ++k) {
        std::vector<char> alive(n, 1);
        std::vector<std::uint32_t> degree(n, 0);
        for (std::uint32_t v = 0; v < n; ++v) {
            degree[v] = static_cast<std::uint32_t>(adj[v].size());
        }
        bool changed = true;
        while (changed) {
            changed = false;
            for (std::uint32_t v = 0; v < n; ++v) {
                if (alive[v] && degree[v] < k) {
                    alive[v] = 0;
                    changed = true;
                    for (std::uint32_t w : adj[v]) {
                        if (alive[w]) {
                            --degree[w];
                        }
                    }
                }
            }
        }
        for (std::uint32_t v = 0; v < n; ++v) {
            if (alive[v]) {
                core[v] = k;
            }
        }
    }

    Reference ref;
    ref.core = core;
    ref.edges = edges;
    ref.edge_support = initial_support;
    ref.edge_truss = truss;
    ref.core_levels = component_stats_for_cores(n, edges, core);
    std::uint32_t max_truss = 0;
    for (std::uint32_t value : truss) {
        max_truss = std::max(max_truss, value);
    }
    if (max_truss >= 2) {
        ref.truss_levels = component_stats_for_truss(n, edges, truss, max_truss);
    }
    return ref;
}

void check_stats(const std::vector<cohesion::LevelStats>& actual,
                 const std::vector<cohesion::LevelStats>& expected) {
    if (actual.size() != expected.size()) {
        std::cerr << "stats size " << actual.size() << " != "
                  << expected.size() << "\n";
        std::abort();
    }
    for (std::size_t i = 0; i < actual.size(); ++i) {
        if (actual[i].level != expected[i].level ||
            actual[i].vertex_count != expected[i].vertex_count ||
            actual[i].edge_count != expected[i].edge_count ||
            actual[i].component_count != expected[i].component_count ||
            actual[i].largest_component_vertices !=
                expected[i].largest_component_vertices ||
            actual[i].largest_component_edges !=
                expected[i].largest_component_edges) {
            std::cerr << "stat mismatch i=" << i
                      << " level=" << actual[i].level
                      << " actual v/e/c/mv/me=" << actual[i].vertex_count
                      << '/' << actual[i].edge_count << '/'
                      << actual[i].component_count << '/'
                      << actual[i].largest_component_vertices << '/'
                      << actual[i].largest_component_edges
                      << " expected=" << expected[i].vertex_count << '/'
                      << expected[i].edge_count << '/'
                      << expected[i].component_count << '/'
                      << expected[i].largest_component_vertices << '/'
                      << expected[i].largest_component_edges << '\n';
            std::abort();
        }
    }
}

void check_case(std::uint32_t n, const std::vector<Edge>& raw) {
    const Reference ref = brute_force(n, raw);
    cohesion::Options options;
    options.include_initial_triangle_support = true;
    options.compute_level_statistics = true;
    const cohesion::Result result =
        cohesion::analyze(n, raw, options);

    assert(result.core_numbers == ref.core);
    assert(result.edge_count == ref.edges.size());
    assert(result.edges.size() == ref.edges.size());
    for (std::size_t i = 0; i < ref.edges.size(); ++i) {
        assert(result.edges[i].u == ref.edges[i].first);
        assert(result.edges[i].v == ref.edges[i].second);
        assert(result.edges[i].triangle_support == ref.edge_support[i]);
        assert(result.edges[i].trussness == ref.edge_truss[i]);
    }
    check_stats(result.core_levels, ref.core_levels);
    check_stats(result.truss_levels, ref.truss_levels);

    std::vector<std::uint32_t> owned;
    owned.reserve(raw.size() * 2);
    for (const Edge& edge : raw) {
        owned.push_back(edge.first);
        owned.push_back(edge.second);
    }
    const cohesion::Result owned_result =
        cohesion::analyze_owned(n, owned, options);
    assert(owned_result.core_numbers == ref.core);
    assert(owned_result.edges.size() == ref.edges.size());
    for (std::size_t i = 0; i < ref.edges.size(); ++i) {
        assert(owned_result.edges[i].u == ref.edges[i].first);
        assert(owned_result.edges[i].v == ref.edges[i].second);
        assert(owned_result.edges[i].triangle_support == ref.edge_support[i]);
        assert(owned_result.edges[i].trussness == ref.edge_truss[i]);
    }
    check_stats(owned_result.core_levels, ref.core_levels);
    check_stats(owned_result.truss_levels, ref.truss_levels);
}

}  // namespace

int main() {
    check_case(0, {});
    check_case(4, {});
    check_case(3, {{0, 1}, {1, 2}, {2, 0}});
    check_case(4, {{0, 1}, {1, 0}, {1, 1}, {1, 2}, {2, 3}, {3, 1}, {2, 1}});
    check_case(8, {{0, 1}, {1, 2}, {2, 0}, {3, 4}, {4, 5}, {5, 3},
                   {0, 3}, {6, 7}, {7, 6}, {5, 5}});

    std::mt19937 rng(0xC0FEEu);
    for (int trial = 0; trial < 300; ++trial) {
        const std::uint32_t n = 1 + (rng() % 11);
        std::vector<Edge> edges;
        const int m = static_cast<int>(rng() % (n * 4 + 1));
        for (int i = 0; i < m; ++i) {
            const std::uint32_t a = rng() % n;
            const std::uint32_t b = rng() % n;
            edges.emplace_back(a, b);
            if ((rng() & 7) == 0) {
                edges.emplace_back(a, b);
            }
        }
        check_case(n, edges);
    }
    for (int trial = 0; trial < 120; ++trial) {
        const std::uint32_t n = 12 + (rng() % 19);
        std::vector<Edge> edges;
        const int m = static_cast<int>(rng() % (n * 5 + 1));
        for (int i = 0; i < m; ++i) {
            const std::uint32_t a = rng() % n;
            const std::uint32_t b = rng() % n;
            edges.emplace_back(a, b);
            if ((rng() & 15) == 0) {
                edges.emplace_back(a, b);
            }
        }
        check_case(n, edges);
    }

    cohesion::Options lenient;
    lenient.strict_vertex_ids = false;
    const auto skipped =
        cohesion::analyze(5, std::vector<Edge>{{0, 1}, {1, 7}, {2, 2}},
                          lenient);
    assert(skipped.edge_count == 1);
    assert(skipped.normalization.invalid_vertex_edges == 1);
    assert(skipped.normalization.ignored_self_loops == 1);

    cohesion::Options strict;
    bool threw = false;
    try {
        cohesion::analyze(5, std::vector<Edge>{{0, 6}}, strict);
    } catch (const cohesion::CohesionError& error) {
        threw = error.code() == cohesion::ErrorCode::vertex_out_of_range;
    }
    assert(threw);

    std::cout << "cohesion tests passed\n";
    return 0;
}
