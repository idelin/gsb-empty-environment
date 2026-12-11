#include "gsb/path_planner.hpp"
#include "geometry_core.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <fstream>
#include <limits>
#include <queue>
#include <random>
#include <string>
#include <sys/resource.h>
#include <utility>
#include <vector>

namespace {

using gsb::Domain;
using gsb::PathPlanner;
using gsb::PathResult;
using gsb::Point;
using gsb::Query;
namespace geo = gsb::geo;

double now_seconds() {
    using clock = std::chrono::steady_clock;
    return std::chrono::duration<double>(clock::now().time_since_epoch()).count();
}

double peak_rss_mib() {
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) != 0) return -1.0;
#if defined(__APPLE__)
    return static_cast<double>(usage.ru_maxrss) / (1024.0 * 1024.0);
#else
    return static_cast<double>(usage.ru_maxrss) / 1024.0;
#endif
}

struct Config {
    int holes = 30;
    int vertices_per_hole_min = 42;
    int vertices_per_hole_max = 54;
    int queries = 1000;
    int cols = 10;
    std::uint64_t seed = 20261212;
    bool force_mesh = true;
    bool compare_oracle = true;
    bool mesh_oracle = false;
    bool verify = true;
    int oracle_queries = 200;
    int dump_query = -1;
};

std::vector<Point> make_hole(std::mt19937_64& rng, double cx, double cy,
                            double rx, double ry, int count) {
    std::uniform_real_distribution<double> angle_jitter(0.0, 0.08);
    std::uniform_real_distribution<double> radius(0.82, 1.08);
    std::vector<Point> ring;
    ring.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
        const double base = 2.0 * M_PI * static_cast<double>(i) / static_cast<double>(count);
        const double angle = base + angle_jitter(rng);
        const double rad = radius(rng);
        ring.push_back({cx + std::cos(angle) * rx * rad,
                        cy + std::sin(angle) * ry * rad});
    }
    return ring;
}

Domain generate_domain(const Config& config, std::mt19937_64& rng) {
    Domain domain;
    const double span = 1.0e8;
    const double half = span * 0.5;
    domain.outer.vertices = {
        {-half, -half}, {half, -half}, {half, half}, {-half, half}};

    const int rows = (config.holes + config.cols - 1) / config.cols;
    const double cell_w = span / static_cast<double>(config.cols);
    const double cell_h = span / static_cast<double>(rows);
    std::uniform_int_distribution<int> vertex_count(config.vertices_per_hole_min,
                                                   config.vertices_per_hole_max);
    std::uniform_real_distribution<double> center_jitter(-0.035, 0.035);

    for (int h = 0; h < config.holes; ++h) {
        const int col = h % config.cols;
        const int row = h / config.cols;
        const double cx = -half + (col + 0.5) * cell_w + center_jitter(rng) * cell_w;
        const double cy = -half + (row + 0.5) * cell_h + center_jitter(rng) * cell_h;
        const double rx = cell_w * (0.13 + 0.05 * std::uniform_real_distribution<double>(0, 1)(rng));
        const double ry = cell_h * (0.10 + 0.06 * std::uniform_real_distribution<double>(0, 1)(rng));
        gsb::Polygon hole;
        hole.vertices = make_hole(rng, cx, cy, rx, ry, vertex_count(rng));
        domain.holes.push_back(std::move(hole));
    }
    return domain;
}

std::vector<Query> generate_queries(const Domain& domain, const Config& config,
                                   std::mt19937_64& rng) {
    const double span = 1.0e8;
    const double half = span * 0.5;
    const int cols = config.cols;
    const int rows = std::max(1, static_cast<int>(domain.holes.size() + cols - 1) / cols);
    const double cell_w = span / static_cast<double>(cols);
    const double cell_h = span / static_cast<double>(rows);
    std::uniform_int_distribution<int> cell_dist(0, cols * rows - 1);
    std::uniform_real_distribution<double> side_dist(0.02, 0.24);
    std::uniform_real_distribution<double> y_dist(0.06, 0.94);
    std::uniform_real_distribution<double> unit(0.0, 1.0);

    auto cell_point = [&](int cell) -> Point {
        const int col = cell % cols;
        const int row = cell / cols;
        const double x0 = -half + col * cell_w;
        const double y0 = -half + row * cell_h;
        const bool left_strip = unit(rng) < 0.5;
        const double x = left_strip
            ? x0 + side_dist(rng) * cell_w
            : x0 + (1.0 - side_dist(rng)) * cell_w;
        const double y = y0 + y_dist(rng) * cell_h;
        return {x, y};
    };

    std::vector<Query> queries;
    queries.reserve(static_cast<std::size_t>(config.queries));
    for (int i = 0; i < config.queries; ++i) {
        Point start = cell_point(cell_dist(rng));
        Point goal = cell_point(cell_dist(rng));
        if (unit(rng) < 0.08) {
            const int edge = static_cast<int>(unit(rng) * 4.0);
            const double t = unit(rng);
            if (edge == 0) start = {-half + t * span, -half};
            else if (edge == 1) start = {half, -half + t * span};
            else if (edge == 2) start = {half - t * span, half};
            else start = {-half, half - t * span};
        }
        if (unit(rng) < 0.08) {
            const int edge = static_cast<int>(unit(rng) * 4.0);
            const double t = unit(rng);
            if (edge == 0) goal = {-half + t * span, -half};
            else if (edge == 1) goal = {half, -half + t * span};
            else if (edge == 2) goal = {half - t * span, half};
            else goal = {-half, half - t * span};
        }
        queries.push_back({start, goal});
    }
    return queries;
}

bool naive_visible(const Domain& domain, const Point& a, const Point& b) {
    if (geo::same_point(a, b)) return true;
    auto ring_visible = [&](const std::vector<Point>& ring) {
        for (std::size_t i = 0; i < ring.size(); ++i) {
            const Point& c = ring[i];
            const Point& d = ring[(i + 1) % ring.size()];
            if (geo::proper_segments_cross(a, b, c, d)) return false;
        }
        return true;
    };
    if (!ring_visible(domain.outer.vertices)) return false;
    for (const gsb::Polygon& hole : domain.holes) {
        if (!ring_visible(hole.vertices)) return false;
    }
    const Point mid{(a.x + b.x) * 0.5, (a.y + b.y) * 0.5};
    return geo::point_in_closed_domain(domain, mid);
}

struct NaiveReference {
    Domain domain;
    std::vector<Point> nodes;
    std::vector<std::vector<std::pair<int, double>>> adjacency;

    explicit NaiveReference(Domain input) : domain(std::move(input)) {
        for (const Point& p : domain.outer.vertices) nodes.push_back(p);
        for (const gsb::Polygon& hole : domain.holes) {
            for (const Point& p : hole.vertices) nodes.push_back(p);
        }
        const int n = static_cast<int>(nodes.size());
        adjacency.assign(static_cast<std::size_t>(n), {});
        for (int i = 0; i < n; ++i) {
            for (int j = i + 1; j < n; ++j) {
                if (!naive_visible(domain, nodes[i], nodes[j])) continue;
                const double weight = geo::distance(nodes[i], nodes[j]);
                adjacency[i].push_back({j, weight});
                adjacency[j].push_back({i, weight});
            }
        }
    }

    double solve_length(const Point& start, const Point& goal) const {
        const int n = static_cast<int>(nodes.size());
        const int source = n;
        const int target = n + 1;
        const int count = n + 2;
        const double inf = std::numeric_limits<double>::infinity();
        std::vector<double> dist(static_cast<std::size_t>(count), inf);
        using Entry = std::pair<double, int>;
        std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>> queue;
        dist[source] = 0.0;
        queue.push({0.0, source});

        auto relax = [&](int to, double value) {
            if (value < dist[static_cast<std::size_t>(to)]) {
                dist[static_cast<std::size_t>(to)] = value;
                queue.push({value, to});
            }
        };

        while (!queue.empty()) {
            auto [current_distance, current] = queue.top();
            queue.pop();
            if (current_distance != dist[static_cast<std::size_t>(current)]) continue;
            if (current == target) break;
            if (current == source) {
                if (naive_visible(domain, start, goal)) {
                    relax(target, geo::distance(start, goal));
                }
                for (int i = 0; i < n; ++i) {
                    if (naive_visible(domain, start, nodes[i])) {
                        relax(i, current_distance + geo::distance(start, nodes[i]));
                    }
                }
            } else {
                if (naive_visible(domain, nodes[current], goal)) {
                    relax(target, current_distance + geo::distance(nodes[current], goal));
                }
                for (auto [next, weight] : adjacency[static_cast<std::size_t>(current)]) {
                    relax(next, current_distance + weight);
                }
            }
        }
        return dist[target];
    }
};

Config parse_args(int argc, char** argv) {
    Config config;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto value = [&]() -> std::string {
            if (i + 1 >= argc) std::exit(2);
            return argv[++i];
        };
        if (arg == "--quick") {
            config.holes = 10;
            config.vertices_per_hole_min = 36;
            config.vertices_per_hole_max = 48;
            config.queries = 1000;
            config.cols = 5;
            config.oracle_queries = 100;
        } else if (arg == "--full") {
            config.holes = 3000;
            config.vertices_per_hole_min = 62;
            config.vertices_per_hole_max = 74;
            config.queries = 50000;
            config.cols = 100;
            config.force_mesh = true;
            config.compare_oracle = false;
        } else if (arg == "--holes") config.holes = std::stoi(value());
        else if (arg == "--queries") config.queries = std::stoi(value());
        else if (arg == "--cols") config.cols = std::stoi(value());
        else if (arg == "--seed") config.seed = static_cast<std::uint64_t>(std::stoull(value()));
        else if (arg == "--exact") config.force_mesh = false;
        else if (arg == "--mesh") config.mesh_oracle = true;
        else if (arg == "--no-oracle") config.compare_oracle = false;
        else if (arg == "--no-verify") config.verify = false;
        else if (arg == "--dump-query") config.dump_query = std::stoi(value());
        else if (arg == "--oracle-queries") config.oracle_queries = std::stoi(value());
        else if (arg == "--help" || arg == "-h") {
            std::cout <<
                "gsb_bench [--quick|--full] [--holes N] [--queries Q] [--cols C] [--seed S] [--exact]\n";
            std::exit(0);
        }
    }
    return config;
}

}  // namespace

int main(int argc, char** argv) {
    const Config config = parse_args(argc, argv);
    std::mt19937_64 rng(config.seed);

    const double generate_start = now_seconds();
    Domain domain = generate_domain(config, rng);
    std::vector<Query> queries = generate_queries(domain, config, rng);
    const double generate_seconds = now_seconds() - generate_start;
    std::size_t boundary_segments = 4;
    for (const gsb::Polygon& hole : domain.holes) boundary_segments += hole.vertices.size();

    std::cout << std::setprecision(12);
    std::cout << "BENCH config holes=" << config.holes
              << " boundary_segments=" << boundary_segments
              << " queries=" << config.queries
              << " generate_seconds=" << generate_seconds
              << " peak_rss_mib_before_solve=" << peak_rss_mib() << '\n';

    const int oracle_count = std::min(config.oracle_queries, config.queries);
    if (config.compare_oracle && boundary_segments <= 20000) {
        const double naive_start = now_seconds();
        NaiveReference naive(domain);
        std::vector<double> naive_lengths(static_cast<std::size_t>(oracle_count));
        for (int i = 0; i < oracle_count; ++i) {
            naive_lengths[static_cast<std::size_t>(i)] =
                naive.solve_length(queries[static_cast<std::size_t>(i)].start,
                                   queries[static_cast<std::size_t>(i)].goal);
        }
        const double naive_seconds = now_seconds() - naive_start;
        std::cout << "NAIVE total_seconds=" << naive_seconds
                  << " graph_nodes=" << naive.nodes.size()
                  << " oracle_queries=" << oracle_count << '\n';

        gsb::PlannerOptions compare_options;
        compare_options.exact_vertex_limit = config.mesh_oracle ? 0 : (config.force_mesh ? 1'200 : 1'200'000);
        const double optimized_start = now_seconds();
        PathPlanner planner(domain, compare_options);
        if (!planner.ready()) {
            std::cerr << "planner failed: " << planner.error() << '\n';
            return 3;
        }
        std::vector<gsb::PathResult> results =
            planner.solve_batch(std::vector<Query>(
                queries.begin(), queries.begin() + oracle_count));
        const double optimized_seconds = now_seconds() - optimized_start;

        double max_relative_error = 0.0;
        int non_ok = 0;
        for (std::size_t i = 0; i < results.size(); ++i) {
            if (!results[i].ok()) {
                ++non_ok;
                continue;
            }
            const double reference = naive_lengths[i];
            const double error = std::abs(results[i].length - reference) /
                                 std::max(1.0, std::abs(reference));
            max_relative_error = std::max(max_relative_error, error);
        }
        std::cout << "OPTIMIZED total_seconds=" << optimized_seconds
                  << " speedup_vs_naive=" << naive_seconds / optimized_seconds
                  << " max_relative_error=" << max_relative_error
                  << " non_ok=" << non_ok
                  << " peak_rss_mib=" << peak_rss_mib() << '\n';
    }

    gsb::PlannerOptions options;
    options.exact_vertex_limit = config.force_mesh ? 0 : 1'200'000;
    options.verify_path = config.verify;
    const double solve_start = now_seconds();
    PathPlanner planner(domain, options);
    if (!planner.ready()) {
        std::cerr << "planner failed: " << planner.error() << '\n';
        return 3;
    }
    const double build_seconds = now_seconds() - solve_start;
    const double batch_start = now_seconds();
    std::vector<gsb::PathResult> results = planner.solve_batch(queries);
    const double batch_seconds = now_seconds() - batch_start;
    int non_ok = 0;
    int printed_errors = 0;
    double total_length = 0.0;
    std::vector<int> status_counts(5, 0);
    for (std::size_t qi = 0; qi < results.size(); ++qi) {
        const PathResult& result = results[qi];
        const int status = static_cast<int>(result.status);
        if (status >= 0 && status < static_cast<int>(status_counts.size())) ++status_counts[status];
        if (!result.ok()) {
            ++non_ok;
            if (printed_errors < 5) {
                std::cerr << "BENCH error query=" << qi << " status=" << static_cast<int>(result.status)
                          << " message=" << result.message << "\n";
                ++printed_errors;
            }
        }
        total_length += result.length;
    }
    const double total_seconds = now_seconds() - solve_start;
    if (config.dump_query >= 0 && config.dump_query < static_cast<int>(results.size())) {
        std::ofstream dump("scratch/scale-case.txt");
        dump << std::setprecision(17) << "GSB-PATH-1\nOUTER " << domain.outer.vertices.size() << '\n';
        for (const Point& p : domain.outer.vertices) dump << p.x << ' ' << p.y << '\n';
        dump << "HOLES " << domain.holes.size() << '\n';
        for (const gsb::Polygon& hole : domain.holes) {
            dump << "HOLE " << hole.vertices.size() << '\n';
            for (const Point& p : hole.vertices) dump << p.x << ' ' << p.y << '\n';
        }
        const Query& q = queries[static_cast<std::size_t>(config.dump_query)];
        dump << "QUERIES 1\n" << q.start.x << ' ' << q.start.y << ' '
             << q.goal.x << ' ' << q.goal.y << '\n';
        const PathResult& r = results[static_cast<std::size_t>(config.dump_query)];
        dump << "RESULT " << static_cast<int>(r.status) << ' ' << r.length << ' ' << r.points.size()
             << ' ' << r.message << '\n';
        for (const Point& p : r.points) dump << "POINT " << p.x << ' ' << p.y << '\n';
    }
    std::cout << "FULL build_seconds=" << build_seconds
              << " batch_seconds=" << batch_seconds
              << " total_seconds=" << total_seconds
              << " queries_per_second=" << config.queries / std::max(1e-9, batch_seconds)
              << " non_ok=" << non_ok
              << " status_counts=" << status_counts[0] << '/' << status_counts[1] << '/'
              << status_counts[2] << '/' << status_counts[3] << '/' << status_counts[4]
              << " verify=" << (config.verify ? 1 : 0)
              << " mean_length=" << total_length / std::max<std::size_t>(1, results.size())
              << " peak_rss_mib=" << peak_rss_mib() << '\n';
    return non_ok == 0 ? 0 : 4;
}
