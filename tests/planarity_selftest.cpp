#include "planar/planarity.hpp"

#include <cassert>
#include <cstdint>
#include <iostream>
#include <numeric>
#include <random>
#include <vector>

namespace {

void expect(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

std::vector<planar::InputEdge> k5() {
    std::vector<planar::InputEdge> e;
    for (std::uint32_t u = 0; u < 5; ++u) {
        for (std::uint32_t v = u + 1; v < 5; ++v) {
            e.push_back({u, v});
        }
    }
    return e;
}

std::vector<planar::InputEdge> k33() {
    std::vector<planar::InputEdge> e;
    for (std::uint32_t u = 0; u < 3; ++u) {
        for (std::uint32_t v = 3; v < 6; ++v) {
            e.push_back({u, v});
        }
    }
    return e;
}

std::uint32_t tail_of(planar::Dart d, const std::vector<planar::InputEdge>& edges) {
    return (d & 1u) == 0 ? edges[d >> 1].u : edges[d >> 1].v;
}

std::uint32_t head_of(planar::Dart d, const std::vector<planar::InputEdge>& edges) {
    return (d & 1u) == 0 ? edges[d >> 1].v : edges[d >> 1].u;
}

void check_embedding(planar::Vertex n, const std::vector<planar::InputEdge>& edges) {
    const auto r = planar::analyze(n, edges);
    expect(r.planar, "random graph should be planar in this test");
    const auto& emb = r.embedding;

    std::vector<int> component(static_cast<std::size_t>(n));
    std::iota(component.begin(), component.end(), 0);
    auto find = [&](int x) {
        while (component[x] != x) {
            component[x] = component[component[x]];
            x = component[x];
        }
        return x;
    };
    auto unite = [&](int a, int b) {
        a = find(a);
        b = find(b);
        if (a != b) {
            component[b] = a;
        }
    };
    for (const auto& e : edges) {
        if (e.u != e.v) {
            unite(static_cast<int>(e.u), static_cast<int>(e.v));
        }
    }
    int components = 0;
    for (planar::Vertex v = 0; v < n; ++v) {
        if (find(v) == static_cast<int>(v)) {
            ++components;
        }
    }

    std::vector<unsigned char> seen_dart(edges.size() * 2, 0);
    for (planar::Vertex v = 0; v < n; ++v) {
        const planar::Dart first = emb.rotation_first[v];
        if (first == planar::kInvalidDart) {
            continue;
        }
        planar::Dart d = first;
        do {
            expect(!seen_dart[d], "dart repeated in rotation");
            seen_dart[d] = 1;
            expect(tail_of(d, edges) == v, "rotation dart has wrong tail");
            d = emb.rotation_next[d];
        } while (d != first);
    }
    for (auto x : seen_dart) {
        expect(x != 0, "dart missing from rotation");
    }

    const std::uint32_t expected_faces =
        n == 0 ? 0u : static_cast<std::uint32_t>(1 + edges.size() - n + components);
    expect(emb.face_count == expected_faces, "Euler face count");

    std::vector<int> dart_face(edges.size() * 2, -1);
    std::vector<unsigned char> ring_seen(edges.size() * 2, 0);
    for (std::uint32_t f = 0; f < emb.face_count; ++f) {
        for (std::uint32_t rr = emb.face_ring_begin[f]; rr < emb.face_ring_begin[f + 1];
             ++rr) {
            const std::uint32_t db = emb.ring_dart_begin[rr];
            const std::uint32_t de = emb.ring_dart_begin[rr + 1];
            if (db == de) {
                expect(emb.ring_isolated_vertex[rr] != planar::kInvalidVertex,
                       "empty ring must be isolated vertex");
                continue;
            }
            expect(emb.ring_isolated_vertex[rr] == planar::kInvalidVertex,
                   "regular ring must not have isolated marker");
            for (std::uint32_t i = db; i < de; ++i) {
                const planar::Dart d = emb.ring_darts[i];
                const planar::Dart next = emb.ring_darts[db + (i - db + 1) % (de - db)];
                expect(head_of(d, edges) == tail_of(next, edges),
                       "face ring is not closed");
                expect(dart_face[d] == -1, "dart appears in multiple face rings");
                dart_face[d] = static_cast<int>(f);
                ring_seen[d] = 1;
            }
        }
    }
    for (auto x : ring_seen) {
        expect(x != 0, "dart missing from face rings");
    }
    for (planar::EdgeId e = 0; e < edges.size(); ++e) {
        expect(emb.edge_face_left[e] == static_cast<std::uint32_t>(dart_face[2 * e]),
               "left dual face");
        expect(emb.edge_face_right[e] == static_cast<std::uint32_t>(dart_face[2 * e + 1]),
               "right dual face");
    }
}

}  // namespace

int main() {
    {
        const auto e = k5();
        expect(!planar::is_planar(5, e), "K5 must be non-planar");
        auto r = planar::analyze(5, e);
        expect(!r.planar, "K5 analyze");
        expect(r.certificate.kind == planar::CertificateKind::K5, "K5 certificate");
        expect(r.certificate.edge_ids.size() == 10, "K5 certificate edges");
    }
    {
        const auto e = k33();
        expect(!planar::is_planar(6, e), "K3,3 must be non-planar");
        auto r = planar::analyze(6, e);
        expect(!r.planar, "K3,3 analyze");
        expect(r.certificate.kind == planar::CertificateKind::K33, "K3,3 certificate");
        expect(r.certificate.edge_ids.size() == 9, "K3,3 certificate edges");
    }
    {
        std::vector<planar::InputEdge> e = {{0, 1}, {1, 2}, {2, 3}, {3, 0}};
        expect(planar::is_planar(4, e), "C4 must be planar");
        auto r = planar::analyze(4, e);
        expect(r.planar, "C4 analyze");
        expect(r.embedding.face_count == 2, "C4 has two faces");
        check_embedding(4, e);
    }
    {
        std::vector<planar::InputEdge> e = {{0, 0}, {0, 0}, {0, 1}, {0, 1}};
        auto r = planar::analyze(2, e);
        expect(r.planar, "loops/parallel edges are planar");
        check_embedding(2, e);
    }
    {
        std::vector<planar::InputEdge> e;
        std::uint32_t next = 6;
        for (std::uint32_t u = 0; u < 3; ++u) {
            for (std::uint32_t v = 3; v < 6; ++v) {
                e.push_back({u, next});
                e.push_back({next, v});
                ++next;
            }
        }
        auto r = planar::analyze(next, e);
        expect(!r.planar, "subdivided K3,3 is non-planar");
        expect(r.certificate.kind == planar::CertificateKind::K33,
               "subdivided K3,3 certificate");
        expect(r.certificate.edge_ids.size() == 18, "subdivided K3,3 edge set");
    }
    {
        // Disconnected components, isolated vertices, loops, parallel edges.
        std::vector<planar::InputEdge> e = {
            {0, 1}, {0, 1}, {1, 0}, {2, 2}, {3, 4}, {4, 5}, {3, 5},
        };
        check_embedding(9, e);
    }
    {
        std::mt19937 rng(0x5eed1234u);
        for (int it = 0; it < 250; ++it) {
            const std::uint32_t n = 1 + (rng() % 28);
            std::vector<planar::InputEdge> e;
            for (std::uint32_t u = 0; u < n; ++u) {
                for (std::uint32_t v = u; v < n; ++v) {
                    const double p = (rng() % 1000) / 1000.0;
                    const double threshold = u == v ? 0.01 : 0.075;
                    if (p < threshold) {
                        e.push_back({u, v});
                        if ((rng() % 40) == 0) {
                            e.push_back({u, v});
                        }
                    }
                }
            }
            if (planar::is_planar(n, e)) {
                check_embedding(n, e);
            } else {
                auto r = planar::analyze(n, e);
                expect(r.certificate.valid(), "random non-planar certificate");
            }
        }
    }
    std::cout << "selftest ok\n";
    return 0;
}
