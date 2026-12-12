#include "planar/planar.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#if defined(__APPLE__) || defined(__linux__)
#include <sys/resource.h>
#endif

namespace {

double peak_rss_megabytes() {
#if defined(__APPLE__)
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
        return static_cast<double>(usage.ru_maxrss) / (1024.0 * 1024.0);
    }
#elif defined(__linux__)
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
        return static_cast<double>(usage.ru_maxrss) / 1024.0;
    }
#endif
    return 0.0;
}

void print_usage() {
    std::cerr
        << "usage:\n"
        << "  planar_cli solve < input.txt\n"
        << "  planar_cli --bench [primitives] [queries]\n"
        << "\n"
        << "input format:\n"
        << "  N\n"
        << "  S x1 y1 x2 y2   (segment, one per line, N records)\n"
        << "  L x1 y1 x2 y2   (infinite line through the two points)\n"
        << "  Q\n"
        << "  x y             (one query per line, Q records)\n";
}

bool read_input(
    std::istream& input,
    std::vector<planar::Primitive>& primitives,
    std::vector<planar::Point2>& queries) {
    std::size_t primitive_count = 0;
    if (!(input >> primitive_count)) {
        return false;
    }
    primitives.clear();
    primitives.reserve(primitive_count);
    for (std::size_t i = 0; i < primitive_count; ++i) {
        std::string kind;
        planar::Point2 a;
        planar::Point2 b;
        if (!(input >> kind >> a.x >> a.y >> b.x >> b.y)) {
            return false;
        }
        if (kind == "S" || kind == "s") {
            primitives.push_back(planar::Primitive::segment(a, b));
        } else if (kind == "L" || kind == "l") {
            primitives.push_back(planar::Primitive::line(a, b));
        } else {
            std::cerr << "unknown primitive kind: " << kind << '\n';
            return false;
        }
    }
    std::size_t query_count = 0;
    if (!(input >> query_count)) {
        return false;
    }
    queries.clear();
    queries.reserve(query_count);
    for (std::size_t i = 0; i < query_count; ++i) {
        planar::Point2 point;
        if (!(input >> point.x >> point.y)) {
            return false;
        }
        queries.push_back(point);
    }
    return true;
}

void print_solution(const planar::Solution& solution) {
    const planar::Arrangement& arrangement = solution.arrangement;
    std::cout << std::setprecision(17);
    std::cout << "{\n";
    std::cout << "  \"vertices\": " << arrangement.vertex_count() << ",\n";
    std::cout << "  \"edges\": " << arrangement.edge_count() << ",\n";
    std::cout << "  \"faces\": " << arrangement.face_count() << ",\n";
    std::cout << "  \"components\": " << arrangement.connected_components() << ",\n";
    std::cout << "  \"euler\": " << arrangement.euler_characteristic() << ",\n";
    std::cout << "  \"unbounded_face\": " << arrangement.unbounded_face() << ",\n";
    std::cout << "  \"geometry\": [\n";
    for (std::size_t i = 0; i < arrangement.vertices().size(); ++i) {
        const planar::Vertex& vertex = arrangement.vertices()[i];
        std::cout << "    [" << vertex.id << ',' << vertex.x << ',' << vertex.y << ']';
        std::cout << (i + 1U == arrangement.vertices().size() ? "\n" : ",\n");
    }
    std::cout << "  ],\n";
    std::cout << "  \"half_edges\": [\n";
    for (std::size_t i = 0; i < arrangement.half_edges().size(); ++i) {
        const planar::HalfEdge& edge = arrangement.half_edges()[i];
        std::cout << "    [" << edge.id << ',' << edge.origin << ','
                  << edge.target << ',' << edge.twin << ',' << edge.next
                  << ',' << edge.prev << ',' << edge.face << ','
                  << (edge.boundary ? 1 : 0) << ']';
        std::cout << (i + 1U == arrangement.half_edges().size() ? "\n" : ",\n");
    }
    std::cout << "  ],\n";
    std::cout << "  \"faces_data\": [\n";
    for (std::size_t i = 0; i < arrangement.faces().size(); ++i) {
        const planar::Face& face = arrangement.faces()[i];
        std::cout << "    {\"id\":" << face.id
                  << ",\"bounded\":" << (face.bounded ? "true" : "false")
                  << ",\"outer\":" << (face.outer ? "true" : "false")
                  << ",\"area\":" << (std::isfinite(face.area) ? face.area : 0.0)
                  << ",\"rings\":[";
        for (std::size_t r = 0; r < face.rings.size(); ++r) {
            const planar::Ring& ring = face.rings[r];
            std::cout << "{\"area\":" << ring.signed_area << ",\"edges\":[";
            for (std::size_t e = 0; e < ring.half_edges.size(); ++e) {
                std::cout << ring.half_edges[e];
                if (e + 1U != ring.half_edges.size()) {
                    std::cout << ',';
                }
            }
            std::cout << "]}";
            if (r + 1U != face.rings.size()) {
                std::cout << ',';
            }
        }
        std::cout << "]}";
        if (i + 1U != arrangement.faces().size()) {
            std::cout << ',';
        }
        std::cout << '\n';
    }
    std::cout << "  ],\n";
    std::cout << "  \"queries\": [\n";
    for (std::size_t i = 0; i < solution.queries.size(); ++i) {
        const planar::QueryResult& query = solution.queries[i];
        std::cout << "    [" << i << ',' << '"' << planar::to_string(query.location)
                  << '"' << ',' << query.face << ',' << query.edge << ','
                  << query.vertex << ']';
        std::cout << (i + 1U == solution.queries.size() ? "\n" : ",\n");
    }
    std::cout << "  ]\n";
    std::cout << "}\n";
}

void run_benchmark(std::size_t primitive_count, std::size_t query_count) {
    std::mt19937_64 random(0x5eedULL);
    std::uniform_real_distribution<double> coordinate(-1000000.0, 1000000.0);
    std::uniform_real_distribution<double> size(0.1, 20.0);
    std::uniform_real_distribution<double> unit(0.0, 1.0);

    std::vector<planar::Primitive> primitives;
    primitives.reserve(primitive_count);
    for (std::size_t i = 0; i < primitive_count; ++i) {
        const double x = coordinate(random);
        const double y = coordinate(random);
        const double length = size(random);
        const double angle = unit(random) * 6.2831853071795864769;
        primitives.push_back(planar::Primitive::segment(
            {x, y},
            {x + std::cos(angle) * length, y + std::sin(angle) * length}));
    }

    std::vector<planar::Point2> queries;
    queries.reserve(query_count);
    for (std::size_t i = 0; i < query_count; ++i) {
        queries.push_back({coordinate(random), coordinate(random)});
    }

    const auto build_start = std::chrono::steady_clock::now();
    planar::Arrangement arrangement = planar::build(primitives);
    const auto build_end = std::chrono::steady_clock::now();

    std::size_t inside = 0;
    std::size_t edge = 0;
    std::size_t vertex = 0;
    std::size_t unbounded = 0;
    const auto query_start = std::chrono::steady_clock::now();
    for (const planar::Point2& point : queries) {
        const planar::QueryResult result = arrangement.locate(point);
        switch (result.location) {
        case planar::Location::inside:
            ++inside;
            break;
        case planar::Location::edge:
            ++edge;
            break;
        case planar::Location::vertex:
            ++vertex;
            break;
        case planar::Location::unbounded:
            ++unbounded;
            break;
        }
    }
    const auto query_end = std::chrono::steady_clock::now();

    const double build_seconds =
        std::chrono::duration<double>(build_end - build_start).count();
    const double query_seconds =
        std::chrono::duration<double>(query_end - query_start).count();
    std::cout << "primitives=" << primitive_count
              << " queries=" << query_count
              << " V=" << arrangement.vertex_count()
              << " E=" << arrangement.edge_count()
              << " F=" << arrangement.face_count()
              << " build_s=" << build_seconds
              << " query_s=" << query_seconds
              << " qps=" << (query_seconds > 0.0
                    ? static_cast<double>(query_count) / query_seconds
                    : 0.0)
              << " inside=" << inside
              << " edge=" << edge
              << " vertex=" << vertex
              << " unbounded=" << unbounded
              << " peak_rss_mb=" << peak_rss_megabytes()
              << '\n';
}

} // namespace

int main(int argc, char** argv) {
    std::ios::sync_with_stdio(false);
    std::cin.tie(nullptr);
    try {
        if (argc >= 2 && std::string(argv[1]) == "--bench") {
            std::size_t primitive_count = 10000;
            std::size_t query_count = 500000;
            if (argc >= 3) {
                primitive_count = static_cast<std::size_t>(std::stoull(argv[2]));
            }
            if (argc >= 4) {
                query_count = static_cast<std::size_t>(std::stoull(argv[3]));
            }
            run_benchmark(primitive_count, query_count);
            return 0;
        }
        if (argc >= 2 && std::string(argv[1]) == "solve") {
            std::vector<planar::Primitive> primitives;
            std::vector<planar::Point2> queries;
            if (!read_input(std::cin, primitives, queries)) {
                std::cerr << "invalid input\n";
                print_usage();
                return 2;
            }
            const planar::Solution solution =
                planar::solve(primitives, queries);
            print_solution(solution);
            return 0;
        }
        print_usage();
        return 1;
    } catch (const planar::GeometryError& error) {
        std::cerr << "geometry error [" << planar::to_string(error.code())
                  << "] object " << error.object_index()
                  << ": " << error.what() << '\n';
        return 3;
    } catch (const std::exception& error) {
        std::cerr << "error: " << error.what() << '\n';
        return 4;
    }
}
