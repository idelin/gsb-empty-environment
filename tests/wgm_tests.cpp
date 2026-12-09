#include "weighted_matching.hpp"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

using namespace wgm;

struct BruteResult {
    i128 weight = 0;
    std::uint32_t cardinality = 0;
};

static BruteResult brute_force(const std::vector<InputEdge>& edges,
                               std::uint32_t n,
                               bool max_card) {
    struct Candidate {
        std::uint32_t a, b;
        std::int64_t w;
    };
    std::vector<Candidate> candidates;
    for (const auto& e : edges) {
        if (e.u >= n || e.v >= n || e.u == e.v) continue;
        candidates.push_back({e.u, e.v, e.weight});
    }
    BruteResult best;
    auto better = [&](i128 w, std::uint32_t card) {
        if (max_card) {
            return card > best.cardinality ||
                   (card == best.cardinality && w > best.weight);
        }
        return w > best.weight;
    };
    // Exhaustive branch-and-bound; enough for the small randomized oracle.
    std::vector<uint8_t> used(n, 0);
    auto dfs = [&](auto&& self, std::uint32_t pos, i128 w, std::uint32_t card) -> void {
        if (pos == candidates.size()) {
            if (better(w, card)) {
                best.weight = w;
                best.cardinality = card;
            }
            return;
        }
        self(self, pos + 1, w, card);
        const auto& c = candidates[pos];
        if (!used[c.a] && !used[c.b]) {
            used[c.a] = used[c.b] = 1;
            self(self, pos + 1, w + c.w, card + 1);
            used[c.a] = used[c.b] = 0;
        }
    };
    dfs(dfs, 0, 0, 0);
    return best;
}

int main() {
    MatchingSolver solver(64, 256);
    std::vector<InputEdge> edges = {
        {0, 1, 5}, {1, 2, 4}, {0, 2, 3},
    };
    auto r = solver.solve(edges.data(), (std::uint32_t)edges.size(), 3, Mode::MaximumWeight);
    std::printf("status=%s total=%s size=%u\n", status_name(r.status),
                format_i128(r.total_weight).c_str(), r.matching_size);
    assert(r.status == Status::Ok);
    assert(r.total_weight == 5);

    std::mt19937 rng(1234567);
    for (std::uint32_t trial = 0; trial < 600; ++trial) {
        std::uint32_t n = 1 + (rng() % 8);
        std::uint32_t m = rng() % 13;
        std::vector<InputEdge> es;
        es.reserve(m);
        for (std::uint32_t i = 0; i < m; ++i) {
            std::uint32_t u = rng() % n;
            std::uint32_t v = rng() % n;
            std::int64_t w = static_cast<std::int64_t>(rng() % 21);
            es.push_back({u, v, w});
        }
        for (bool maxcard : {false, true}) {
            if (trial <= 12) {
                std::printf("edges:");
                for (const auto& e : es) {
                    std::printf(" (%u,%u,%lld)", e.u, e.v, (long long)e.weight);
                }
                std::printf("\n");
                std::fflush(stdout);
            }
            if (!maxcard) {
                std::printf("trial %u n=%u m=%u\n", trial, n,
                            (std::uint32_t)es.size());
                std::fflush(stdout);
            }
            std::printf("  mode=%d\n", (int)maxcard);
            std::fflush(stdout);
            Mode mode = maxcard ? Mode::MaximumCardinalityThenWeight
                                : Mode::MaximumWeight;
            auto got = solver.solve(es.data(), (std::uint32_t)es.size(), n, mode);
            std::string err;
            bool vok = verify_certificate(es.data(), (std::uint32_t)es.size(), n,
                                          got, &err);
            BruteResult want = brute_force(es, n, maxcard);
            if (!got.ok() || !vok || got.total_weight != want.weight ||
                (maxcard && got.matching_size != want.cardinality)) {
                std::printf("FAIL trial=%u n=%u m=%u maxcard=%d status=%s "
                            "gotW=%s wantW=%s gotK=%u wantK=%u verify=%s %s\n",
                            trial, n, (std::uint32_t)es.size(), (int)maxcard,
                            status_name(got.status),
                            format_i128(got.total_weight).c_str(),
                            format_i128(want.weight).c_str(),
                            got.matching_size, want.cardinality,
                            vok ? "ok" : "BAD", err.c_str());
                for (const auto& e : es) {
                    std::printf("  (%u,%u,%lld)\n", e.u, e.v,
                                (long long)e.weight);
                }
                std::printf("matching:");
                for (std::uint32_t i = 0; i < got.matching_size; ++i) {
                    std::printf(" %u-%u(w=%lld,e=%u)", got.matching[i].u,
                                got.matching[i].v,
                                (long long)got.matching[i].weight,
                                got.matching[i].edge_index);
                }
                std::printf("\nvertex duals:");
                for (std::uint32_t i = 0; i < n; ++i) {
                    std::printf(" %s", format_i128(got.certificate.vertex_dual2[i]).c_str());
                }
                std::printf("\nblossoms: %u\n", got.certificate.blossom_count);
                for (std::uint32_t i = 0; i < got.certificate.blossom_count; ++i) {
                    const BlossomNode& b = got.certificate.blossoms[i];
                    std::printf("  b%u parent=%d card=%u dual2=%s children:",
                                i, b.parent, b.cardinality,
                                format_i128(b.dual2).c_str());
                    for (std::uint32_t k = 0; k < b.child_count; ++k) {
                        std::printf(" %u", got.certificate.children[b.first_child + k]);
                    }
                    std::printf("\n");
                }
                return 1;
            }
        }
    }
    std::printf("all randomized tests passed\n");
    return 0;
}
