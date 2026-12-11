#include "planar/planarity.hpp"

#include <cstdint>
#include <chrono>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#if defined(__unix__) || defined(__APPLE__)
#include <sys/resource.h>
#endif

namespace {

void usage(const char* argv0) {
    std::cerr
        << "usage: " << argv0
        << " [--one-based] [--decision] [--no-certificate] [--stats] [input]\n"
        << "input format: first line 'n m', followed by m lines 'u v'.\n";
}

bool read_graph(std::istream& in, bool one_based, planar::Vertex& n,
                std::vector<planar::InputEdge>& edges) {
    std::uint64_t m = 0;
    if (!(in >> n >> m)) {
        return false;
    }
    if (m > static_cast<std::uint64_t>(planar::kInvalidEdge)) {
        return false;
    }
    edges.resize(static_cast<std::size_t>(m));
    for (auto& e : edges) {
        std::uint64_t u = 0;
        std::uint64_t v = 0;
        if (!(in >> u >> v)) {
            return false;
        }
        if (one_based) {
            if (u == 0 || v == 0) {
                return false;
            }
            --u;
            --v;
        }
        if (u >= n || v >= n) {
            return false;
        }
        e.u = static_cast<planar::Vertex>(u);
        e.v = static_cast<planar::Vertex>(v);
    }
    return true;
}

void write_planar(const planar::Result& result, std::ostream& out) {
    const auto& emb = result.embedding;
    out << "PLANAR 1\n";
    out << "N " << emb.vertex_count << '\n';
    out << "M " << emb.edge_count << '\n';
    out << "C " << emb.component_count << '\n';
    out << "ROTATION\n";
    for (planar::Vertex v = 0; v < emb.vertex_count; ++v) {
        const planar::Dart first = emb.rotation_first[v];
        std::uint32_t degree = 0;
        if (first != planar::kInvalidDart) {
            planar::Dart d = first;
            do {
                ++degree;
                d = emb.rotation_next[d];
            } while (d != first);
        }
        out << v << ' ' << degree;
        if (first != planar::kInvalidDart) {
            planar::Dart d = first;
            do {
                out << ' ' << d;
                d = emb.rotation_next[d];
            } while (d != first);
        }
        out << '\n';
    }

    out << "FACES " << emb.face_count << '\n';
    for (std::uint32_t f = 0; f < emb.face_count; ++f) {
        const std::uint32_t rb = emb.face_ring_begin[f];
        const std::uint32_t re = emb.face_ring_begin[f + 1];
        out << "FACE " << f << ' ' << (re - rb) << '\n';
        for (std::uint32_t r = rb; r < re; ++r) {
            const std::uint32_t db = emb.ring_dart_begin[r];
            const std::uint32_t de = emb.ring_dart_begin[r + 1];
            const planar::Vertex isolated = emb.ring_isolated_vertex[r];
            out << "RING " << (de - db) << ' '
                << (isolated == planar::kInvalidVertex ? -1
                                                       : static_cast<long long>(isolated));
            for (std::uint32_t i = db; i < de; ++i) {
                out << ' ' << emb.ring_darts[i];
            }
            out << '\n';
        }
    }

    out << "DUAL " << emb.edge_count << '\n';
    for (planar::EdgeId e = 0; e < emb.edge_count; ++e) {
        out << e << ' ' << emb.edge_face_left[e] << ' ' << emb.edge_face_right[e]
            << '\n';
    }
}

void write_nonplanar(const planar::Result& result, planar::Vertex n,
                     planar::EdgeId m, std::ostream& out) {
    const auto& cert = result.certificate;
    out << "NONPLANAR 1\n";
    out << "N " << n << '\n';
    out << "M " << m << '\n';
    if (!cert.valid()) {
        out << "CERTIFICATE 0\n";
        return;
    }
    out << "CERTIFICATE 1\n";
    if (cert.kind == planar::CertificateKind::K5) {
        out << "TYPE K5\n";
    } else {
        out << "TYPE K3,3\n";
    }
    out << "COREVERT " << cert.core_vertices.size();
    for (auto v : cert.core_vertices) {
        out << ' ' << v;
    }
    out << '\n';
    out << "PART " << cert.side_a.size();
    for (auto v : cert.side_a) {
        out << ' ' << v;
    }
    out << '\n';
    out << "PART " << cert.side_b.size();
    for (auto v : cert.side_b) {
        out << ' ' << v;
    }
    out << '\n';
    for (const auto& path : cert.paths) {
        out << "COREEDGE " << path.a << ' ' << path.b << ' ' << path.edges.size();
        for (auto e : path.edges) {
            out << ' ' << e;
        }
        out << '\n';
    }
    out << "CERTEDGES " << cert.edge_ids.size();
    for (auto e : cert.edge_ids) {
        out << ' ' << e;
    }
    out << '\n';
}

}  // namespace

int main(int argc, char** argv) {
    std::ios::sync_with_stdio(false);
    std::cin.tie(nullptr);

    bool one_based = false;
    bool decision_only = false;
    bool want_certificate = true;
    bool print_stats = false;
    std::string input_path;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--one-based") {
            one_based = true;
        } else if (arg == "--decision") {
            decision_only = true;
        } else if (arg == "--no-certificate") {
            want_certificate = false;
        } else if (arg == "--stats") {
            print_stats = true;
        } else if (arg == "-h" || arg == "--help") {
            usage(argv[0]);
            return 0;
        } else if (!arg.empty() && arg[0] == '-') {
            usage(argv[0]);
            return 2;
        } else {
            input_path = arg;
        }
    }

    std::ifstream file;
    std::istream* input = &std::cin;
    if (!input_path.empty()) {
        file.open(input_path);
        if (!file) {
            std::cerr << "cannot open input: " << input_path << '\n';
            return 2;
        }
        input = &file;
    }

    planar::Vertex n = 0;
    std::vector<planar::InputEdge> edges;
    if (!read_graph(*input, one_based, n, edges)) {
        std::cerr << "invalid graph input\n";
        return 2;
    }

    if (decision_only) {
        const auto start = std::chrono::steady_clock::now();
        const bool planar = planar::is_planar(n, edges);
        const auto finish = std::chrono::steady_clock::now();
        std::cout << (planar ? "PLANAR\n" : "NONPLANAR\n");
        if (print_stats) {
            const auto elapsed =
                std::chrono::duration_cast<std::chrono::microseconds>(finish - start).count();
            std::cerr << "PLANAR_STATS elapsed_us=" << elapsed;
#if defined(__unix__) || defined(__APPLE__)
            rusage usage{};
            if (getrusage(RUSAGE_SELF, &usage) == 0) {
#if defined(__APPLE__)
                std::cerr << " maxrss_bytes=" << usage.ru_maxrss;
#else
                std::cerr << " maxrss_kb=" << usage.ru_maxrss;
#endif
            }
#endif
            std::cerr << '\n';
        }
        return 0;
    }

    const auto start = std::chrono::steady_clock::now();
    planar::Result result = planar::analyze(n, edges, want_certificate);
    const auto finish = std::chrono::steady_clock::now();
    if (result.planar) {
        write_planar(result, std::cout);
    } else {
        write_nonplanar(result, n, static_cast<planar::EdgeId>(edges.size()), std::cout);
    }
    if (print_stats) {
        const auto elapsed =
            std::chrono::duration_cast<std::chrono::microseconds>(finish - start).count();
        std::cerr << "PLANAR_STATS elapsed_us=" << elapsed;
#if defined(__unix__) || defined(__APPLE__)
        rusage usage{};
        if (getrusage(RUSAGE_SELF, &usage) == 0) {
#if defined(__APPLE__)
            std::cerr << " maxrss_bytes=" << usage.ru_maxrss;
#else
            std::cerr << " maxrss_kb=" << usage.ru_maxrss;
#endif
        }
#endif
        std::cerr << '\n';
    }
    return 0;
}
