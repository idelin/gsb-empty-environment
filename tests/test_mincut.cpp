#include "mincut/mincut.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <functional>
#include <iostream>
#include <limits>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using mincut::CutValue;
using mincut::MinCutGraph;

struct RawEdge {
    int u;
    int v;
    long double weight;
    std::uint64_t integer_weight;
    bool integer;
};

long double brute_pair(const std::vector<RawEdge>& edges, int n, int s, int t) {
    long double best = std::numeric_limits<long double>::infinity();
    for (int mask = 0; mask < (1 << n); ++mask) {
        if (((mask >> s) & 1) == ((mask >> t) & 1)) {
            continue;
        }
        long double cut = 0;
        for (const RawEdge& e : edges) {
            if (e.u == e.v) {
                continue;
            }
            if ((((mask >> e.u) & 1) != ((mask >> e.v) & 1))) {
                cut += e.integer ? static_cast<long double>(e.integer_weight)
                                 : e.weight;
            }
        }
        best = std::min(best, cut);
    }
    return best;
}

long double brute_global(const std::vector<RawEdge>& edges, int n) {
    if (n <= 1) {
        return 0;
    }
    long double best = std::numeric_limits<long double>::infinity();
    for (int mask = 0; mask < (1 << n); ++mask) {
        if (mask == 0 || mask == (1 << n) - 1) {
            continue;
        }
        long double cut = 0;
        for (const RawEdge& e : edges) {
            if (e.u == e.v) {
                continue;
            }
            if ((((mask >> e.u) & 1) != ((mask >> e.v) & 1))) {
                cut += e.integer ? static_cast<long double>(e.integer_weight)
                                 : e.weight;
            }
        }
        best = std::min(best, cut);
    }
    return best;
}

long double edge_sum(const std::vector<mincut::CutEdge>& edges) {
    long double sum = 0;
    for (const auto& e : edges) {
        sum += e.capacity.approx_value();
    }
    return sum;
}

bool separates(const std::vector<std::uint8_t>& partition, int s, int t) {
    return partition[s] != partition[t];
}

bool cut_edges_separate(const std::vector<RawEdge>& raw,
                        const std::vector<mincut::CutEdge>& cut,
                        int n, int s, int t) {
    std::vector<std::vector<int>> adjacency(n);
    for (const RawEdge& e : raw) {
        if (e.u == e.v) {
            continue;
        }
        bool removed = false;
        for (const auto& c : cut) {
            if ((c.u == e.u && c.v == e.v) || (c.u == e.v && c.v == e.u)) {
                removed = true;
                break;
            }
        }
        if (!removed) {
            adjacency[e.u].push_back(e.v);
            adjacency[e.v].push_back(e.u);
        }
    }
    std::vector<int> stack{s};
    std::vector<char> seen(n, 0);
    seen[s] = 1;
    while (!stack.empty()) {
        int v = stack.back();
        stack.pop_back();
        for (int w : adjacency[v]) {
            if (!seen[w]) {
                seen[w] = 1;
                stack.push_back(w);
            }
        }
    }
    return !seen[t];
}

void test_deterministic_cases() {
    {
        MinCutGraph graph(4);
        graph.add_edge(0, 1, 3);
        graph.add_edge(1, 2, 1);
        graph.add_edge(2, 3, 4);
        graph.add_edge(0, 3, 2);
        auto global = graph.global_min_cut();
        assert(global.value.approx_value() == 3);
        assert(separates(global.partition, 0, 2));
        assert(edge_sum(global.cut_edges) == global.value.approx_value());
    }
    {
        MinCutGraph graph(4);
        graph.add_edge(0, 1, 5);
        graph.add_edge(1, 2, 5);
        graph.add_edge(2, 3, 5);
        graph.add_edge(3, 0, 5);
        graph.add_edge(0, 2, 5);
        graph.add_edge(1, 3, 5);
        auto p = graph.min_cut_edges(0, 3);
        assert(p.value.approx_value() == 15);
        assert(separates(p.partition, 0, 3));
        assert(edge_sum(p.cut_edges) == 15);
        assert(cut_edges_separate(
            {{0, 1, 5, 5, true}, {1, 2, 5, 5, true}, {2, 3, 5, 5, true},
             {3, 0, 5, 5, true}, {0, 2, 5, 5, true}, {1, 3, 5, 5, true}},
            p.cut_edges, 4, 0, 3));
    }
    {
        MinCutGraph graph(5);
        graph.add_edge(0, 1, 7);
        graph.add_edge(2, 3, 9);
        // vertex 4 isolated
        auto global = graph.global_min_cut();
        assert(global.value.approx_value() == 0);
        assert(global.cut_edges.empty());
        assert(graph.min_cut(0, 2).approx_value() == 0);
        assert(graph.min_cut_edges(0, 2).cut_edges.empty());
    }
    {
        MinCutGraph graph(1);
        auto global = graph.global_min_cut();
        assert(global.value.approx_value() == 0);
        assert(global.partition.size() == 1);
        assert(graph.min_cut(0, 0).approx_value() == 0);
    }
    {
        MinCutGraph graph(0);
        auto global = graph.global_min_cut();
        assert(global.partition.empty());
        assert(global.cut_edges.empty());
    }
}

void test_parallel_and_large_integers() {
    {
        MinCutGraph graph(3);
        graph.add_edge(0, 1, std::uint64_t(1) << 63);
        graph.add_edge(0, 1, std::uint64_t(1) << 63);
        graph.add_edge(1, 2, std::uint64_t(1) << 62);
        auto global = graph.global_min_cut();
        assert(global.value.is_exact_integer());
        assert(global.value.exact_value() ==
               (static_cast<unsigned __int128>(1) << 62));
        auto pair = graph.min_cut_edges(0, 2);
        assert(pair.value.exact_value() ==
               (static_cast<unsigned __int128>(1) << 62));
        unsigned __int128 sum = 0;
        for (const auto& e : pair.cut_edges) {
            sum += e.capacity.exact_value();
        }
        assert(sum == pair.value.exact_value());
    }
    {
        MinCutGraph graph(2);
        const std::uint64_t maximum =
            std::numeric_limits<std::uint64_t>::max();
        graph.add_edge(0, 1, maximum);
        graph.add_edge(0, 1, maximum);
        auto global = graph.global_min_cut();
        const unsigned __int128 expected =
            static_cast<unsigned __int128>(maximum) * 2;
        assert(global.value.exact_value() == expected);
        bool threw = false;
        try {
            (void)global.value.checked_uint64();
        } catch (const std::overflow_error&) {
            threw = true;
        }
        assert(threw);
    }
}

void test_validation() {
    MinCutGraph graph(3);
    auto expect_invalid = [](const std::function<void()>& fn) {
        bool threw = false;
        try {
            fn();
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        assert(threw);
    };
    expect_invalid([&] { graph.add_edge(0, 1, -1.0); });
    expect_invalid([&] {
        graph.add_edge(0, 1,
                       std::numeric_limits<double>::infinity());
    });
    expect_invalid([&] {
        graph.add_edge(0, 1,
                       std::numeric_limits<double>::quiet_NaN());
    });
    auto expect_out_of_range = [](const std::function<void()>& fn) {
        bool threw = false;
        try {
            fn();
        } catch (const std::out_of_range&) {
            threw = true;
        }
        assert(threw);
    };
    expect_out_of_range([&] { graph.add_edge(-1, 0, 1.0); });
    expect_out_of_range([&] { graph.add_edge(0, 3, 1.0); });
    expect_out_of_range([&] { (void)graph.min_cut(0, 5); });
    bool threw_logic = false;
    try {
        graph.build();
        graph.add_edge(0, 1, 1.0);
    } catch (const std::logic_error&) {
        threw_logic = true;
    }
    assert(threw_logic);
}

void test_random_small_graphs() {
    std::mt19937_64 rng(0xC0FFEE);
    for (int trial = 0; trial < 400; ++trial) {
        const int n = 2 + static_cast<int>(rng() % 7);
        const int m = static_cast<int>(rng() % (n * n + 1));
        std::vector<RawEdge> raw;
        MinCutGraph graph(n);
        for (int i = 0; i < m; ++i) {
            const int u = static_cast<int>(rng() % n);
            const int v = static_cast<int>(rng() % n);
            const std::uint64_t w = 1 + rng() % 1000;
            raw.push_back({u, v, static_cast<long double>(w), w, true});
            graph.add_edge(u, v, w);
        }
        auto global = graph.global_min_cut();
        const long double expected_global = brute_global(raw, n);
        if (global.value.approx_value() != expected_global) {
            std::cerr << "global mismatch trial " << trial
                      << " got " << global.value.to_string()
                      << " expected " << static_cast<double>(expected_global)
                      << "\n";
            std::abort();
        }
        if (expected_global > 0) {
            assert(!global.cut_edges.empty());
            long double sum = 0;
            for (const auto& e : global.cut_edges) {
                sum += e.capacity.approx_value();
            }
            assert(sum == global.value.approx_value());
        }
        for (int s = 0; s < n; ++s) {
            for (int t = 0; t < n; ++t) {
                if (s == t) {
                    continue;
                }
                const long double expected = brute_pair(raw, n, s, t);
                const long double got =
                    graph.min_cut(s, t).approx_value();
                if (got != expected) {
                    std::cerr << "pair mismatch trial " << trial
                              << " pair " << s << "," << t << " got "
                              << got << " expected "
                              << static_cast<double>(expected) << "\n";
                    for (const auto& e : raw) {
                        std::cerr << "  " << e.u << " " << e.v << " "
                                  << static_cast<double>(e.weight) << "\n";
                    }
                    std::abort();
                }
                auto edge_cut = graph.min_cut_edges(s, t);
                if (edge_cut.value.approx_value() != expected) {
                    std::cerr << "edge-cut mismatch trial " << trial
                              << " pair " << s << "," << t << " tree "
                              << got << " edge-cut "
                              << edge_cut.value.approx_value() << " expected "
                              << static_cast<double>(expected) << "\n";
                    for (const auto& e : raw) {
                        std::cerr << "  " << e.u << " " << e.v << " "
                                  << static_cast<double>(e.weight) << "\n";
                    }
                    std::abort();
                }
                if (expected > 0) {
                    assert(separates(edge_cut.partition, s, t));
                    assert(edge_sum(edge_cut.cut_edges) == expected);
                    assert(cut_edges_separate(raw, edge_cut.cut_edges, n,
                                              s, t));
                } else {
                    assert(edge_cut.cut_edges.empty());
                }
            }
        }
    }
}

void test_floating_graphs() {
    std::mt19937_64 rng(0x1234567);
    for (int trial = 0; trial < 120; ++trial) {
        const int n = 2 + static_cast<int>(rng() % 6);
        const int m = static_cast<int>(rng() % (n * n + 1));
        std::vector<RawEdge> raw;
        MinCutGraph graph(n);
        for (int i = 0; i < m; ++i) {
            const int u = static_cast<int>(rng() % n);
            const int v = static_cast<int>(rng() % n);
            const long double w =
                static_cast<long double>(1 + rng() % 1000) /
                static_cast<long double>(1 + rng() % 17);
            raw.push_back({u, v, w, 0, false});
            graph.add_edge(u, v, static_cast<double>(w));
        }
        auto global = graph.global_min_cut();
        const long double expected_global = brute_global(raw, n);
        const long double error =
            std::fabs(global.value.approx_value() - expected_global);
        const long double relative =
            expected_global == 0 ? error : error / expected_global;
        assert(relative < 1e-11L);
        for (int s = 0; s < n; ++s) {
            for (int t = 0; t < n; ++t) {
                if (s == t) {
                    continue;
                }
                const long double expected = brute_pair(raw, n, s, t);
                const long double got =
                    graph.min_cut(s, t).approx_value();
                const long double pair_error = std::fabs(got - expected);
                const long double pair_relative =
                    expected == 0 ? pair_error : pair_error / expected;
                if (pair_relative >= 1e-11L) {
                    std::cerr << "float mismatch trial " << trial
                              << " pair " << s << "," << t << " got "
                              << static_cast<double>(got) << " expected "
                              << static_cast<double>(expected) << "\n";
                    std::abort();
                }
            }
        }
    }
}

void test_batch_queries() {
    MinCutGraph graph(8);
    for (int i = 0; i < 8; ++i) {
        graph.add_edge(i, (i + 1) % 8, std::uint64_t(1 + i));
        graph.add_edge(i, (i + 3) % 8, std::uint64_t(10 + i));
    }
    std::vector<std::pair<int, int>> pairs;
    for (int s = 0; s < 8; ++s) {
        for (int t = 0; t < 8; ++t) {
            if (s != t) {
                pairs.emplace_back(s, t);
            }
        }
    }
    auto values = graph.min_cut_values(pairs);
    auto cuts = graph.min_cut_edges(pairs);
    assert(values.size() == pairs.size());
    assert(cuts.size() == pairs.size());
    for (std::size_t i = 0; i < pairs.size(); ++i) {
        assert(values[i].exact_value() == cuts[i].value.exact_value());
    }
}

}  // namespace

int main() {
    test_deterministic_cases();
    test_parallel_and_large_integers();
    test_validation();
    test_random_small_graphs();
    test_floating_graphs();
    test_batch_queries();
    std::cout << "mincut tests passed\n";
    return 0;
}
