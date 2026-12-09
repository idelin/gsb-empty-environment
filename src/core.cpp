#include "wd/weighted_disk.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <numeric>
#include <queue>
#include <random>
#include <span>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace wd {
namespace {

constexpr double kPi = 3.141592653589793238462643383279502884;
constexpr double kTwoPi = 2.0 * kPi;

struct KahanSum {
    double sum = 0.0;
    double correction = 0.0;

    void add(double value) {
        double y = value - correction;
        double next = sum + y;
        correction = (next - sum) - y;
        sum = next;
    }

    double value() const { return sum + correction; }
};

struct Site {
    double x = 0.0;
    double y = 0.0;
    double abs_x = 0.0;
    double abs_y = 0.0;
    double weight = 0.0;
    std::uint64_t count = 0;
};

struct Coverage {
    double weight = 0.0;
    std::uint64_t count = 0;
};

struct Node {
    double min_x = 0.0;
    double min_y = 0.0;
    double max_x = 0.0;
    double max_y = 0.0;
    double weight = 0.0;
    std::uint64_t total_count = 0;
    double centroid_x = 0.0;
    double centroid_y = 0.0;
    std::uint32_t begin = 0;
    std::uint32_t end = 0;
    int left = -1;
    int right = -1;
};

class Tree {
public:
    std::vector<Site> sites;
    std::vector<Node> nodes;
    int root = -1;
    static constexpr std::uint32_t kLeafSize = 16;

    explicit Tree(std::vector<Site> input) : sites(std::move(input)) {
        nodes.reserve((sites.size() / kLeafSize + 2) * 2);
        root = build(0, static_cast<std::uint32_t>(sites.size()));
    }

    Coverage evaluate(double cx, double cy, double radius) const {
        KahanSum weight;
        std::uint64_t count = 0;
        evaluate_node(root, cx, cy, radius, weight, count);
        return {weight.value(), count};
    }

    double circle_weight(double cx, double cy, double radius) const {
        KahanSum weight;
        std::uint64_t count = 0;
        evaluate_node(root, cx, cy, radius, weight, count);
        return weight.value();
    }

    void collect_within(double cx, double cy, double radius,
                        std::vector<std::uint32_t>& out) const {
        collect_node(root, cx, cy, radius, out);
    }

private:
    int build(std::uint32_t begin, std::uint32_t end) {
        Node node;
        node.begin = begin;
        node.end = end;

        double min_x = std::numeric_limits<double>::infinity();
        double min_y = std::numeric_limits<double>::infinity();
        double max_x = -std::numeric_limits<double>::infinity();
        double max_y = -std::numeric_limits<double>::infinity();
        double total_weight = 0.0;
        std::uint64_t total_count = 0;
        double weighted_x = 0.0;
        double weighted_y = 0.0;
        for (std::uint32_t i = begin; i < end; ++i) {
            const Site& site = sites[i];
            min_x = std::min(min_x, site.x);
            min_y = std::min(min_y, site.y);
            max_x = std::max(max_x, site.x);
            max_y = std::max(max_y, site.y);
            total_weight += site.weight;
            total_count += site.count;
            weighted_x += site.weight * site.x;
            weighted_y += site.weight * site.y;
        }
        node.min_x = min_x;
        node.min_y = min_y;
        node.max_x = max_x;
        node.max_y = max_y;
        node.weight = total_weight;
        node.total_count = total_count;
        node.centroid_x = total_weight > 0.0 ? weighted_x / total_weight
                                             : 0.5 * (min_x + max_x);
        node.centroid_y = total_weight > 0.0 ? weighted_y / total_weight
                                             : 0.5 * (min_y + max_y);

        if (end - begin <= kLeafSize) {
            nodes.push_back(node);
            return static_cast<int>(nodes.size()) - 1;
        }

        const double range_x = max_x - min_x;
        const double range_y = max_y - min_y;
        const std::uint32_t middle = begin + (end - begin) / 2;
        if (range_x >= range_y) {
            std::nth_element(sites.begin() + begin, sites.begin() + middle,
                             sites.begin() + end,
                             [](const Site& a, const Site& b) {
                                 if (a.x != b.x) return a.x < b.x;
                                 return a.y < b.y;
                             });
        } else {
            std::nth_element(sites.begin() + begin, sites.begin() + middle,
                             sites.begin() + end,
                             [](const Site& a, const Site& b) {
                                 if (a.y != b.y) return a.y < b.y;
                                 return a.x < b.x;
                             });
        }

        int left = build(begin, middle);
        int right = build(middle, end);
        node.left = left;
        node.right = right;
        nodes.push_back(node);
        return static_cast<int>(nodes.size()) - 1;
    }

    static double closest_sq(const Node& node, double cx, double cy) {
        double dx = 0.0;
        double dy = 0.0;
        if (cx < node.min_x) dx = node.min_x - cx;
        else if (cx > node.max_x) dx = cx - node.max_x;
        if (cy < node.min_y) dy = node.min_y - cy;
        else if (cy > node.max_y) dy = cy - node.max_y;
        return dx * dx + dy * dy;
    }

    static double farthest_sq(const Node& node, double cx, double cy) {
        double dx = std::max(std::abs(cx - node.min_x), std::abs(cx - node.max_x));
        double dy = std::max(std::abs(cy - node.min_y), std::abs(cy - node.max_y));
        return dx * dx + dy * dy;
    }

    static bool inside(const Site& site, double cx, double cy, double radius) {
        const double dx = site.x - cx;
        const double dy = site.y - cy;
        const double distance_sq = dx * dx + dy * dy;
        const double radius_sq = radius * radius;
        const double scale = std::max(1.0, std::max(std::abs(dx), std::abs(dy)));
        const double tolerance = 128.0 * std::numeric_limits<double>::epsilon() *
                                 scale * scale;
        return distance_sq <= radius_sq + tolerance;
    }

    void evaluate_node(int node_id, double cx, double cy, double radius,
                       KahanSum& weight, std::uint64_t& count) const {
        const Node& node = nodes[node_id];
        const double radius_sq = radius * radius;
        if (closest_sq(node, cx, cy) > radius_sq +
                                16.0 * std::numeric_limits<double>::epsilon() *
                                    std::max(1.0, radius_sq)) {
            return;
        }
        if (farthest_sq(node, cx, cy) <= radius_sq +
                                             16.0 * std::numeric_limits<double>::epsilon() *
                                                 std::max(1.0, radius_sq)) {
            weight.add(node.weight);
            count += node.total_count;
            return;
        }

        if (node.left < 0) {
            for (std::uint32_t i = node.begin; i < node.end; ++i) {
                const Site& site = sites[i];
                if (inside(site, cx, cy, radius)) {
                    weight.add(site.weight);
                    count += site.count;
                }
            }
            return;
        }
        evaluate_node(node.left, cx, cy, radius, weight, count);
        evaluate_node(node.right, cx, cy, radius, weight, count);
    }

    void collect_node(int node_id, double cx, double cy, double radius,
                      std::vector<std::uint32_t>& out) const {
        const Node& node = nodes[node_id];
        if (closest_sq(node, cx, cy) > radius * radius) return;
        if (node.left < 0) {
            for (std::uint32_t i = node.begin; i < node.end; ++i) {
                const Site& site = sites[i];
                double dx = site.x - cx;
                double dy = site.y - cy;
                if (dx * dx + dy * dy <= radius * radius +
                                      128.0 * std::numeric_limits<double>::epsilon() *
                                          std::max(1.0, radius * radius)) {
                    out.push_back(i);
                }
            }
            return;
        }
        collect_node(node.left, cx, cy, radius, out);
        collect_node(node.right, cx, cy, radius, out);
    }
};

struct Frame {
    double origin_x = 0.0;
    double origin_y = 0.0;
    double total_weight = 0.0;
    std::uint64_t total_count = 0;
    double bbox_min_x = 0.0;
    double bbox_min_y = 0.0;
    double bbox_max_x = 0.0;
    double bbox_max_y = 0.0;
    double cover_all_radius = 0.0;
    const Point* points = nullptr;
    std::size_t point_count = 0;
    Tree tree;
    std::vector<std::uint32_t> heavy_indices;

    Frame(const Point* input, std::size_t count)
        : points(input), point_count(count), tree(build_sites(input, count, this)) {
        heavy_indices.resize(tree.sites.size());
        std::iota(heavy_indices.begin(), heavy_indices.end(), std::uint32_t{0});
        constexpr std::size_t kHeavyKeep = 4096;
        const std::size_t heavy_count = std::min(heavy_indices.size(), kHeavyKeep);
        auto heavy_compare = [&](std::uint32_t a, std::uint32_t b) {
            const Site& sa = tree.sites[a];
            const Site& sb = tree.sites[b];
            if (sa.weight != sb.weight) return sa.weight > sb.weight;
            if (sa.x != sb.x) return sa.x < sb.x;
            return sa.y < sb.y;
        };
        if (heavy_indices.size() > heavy_count) {
            std::partial_sort(heavy_indices.begin(),
                              heavy_indices.begin() + heavy_count,
                              heavy_indices.end(), heavy_compare);
            heavy_indices.resize(heavy_count);
        } else {
            std::sort(heavy_indices.begin(), heavy_indices.end(), heavy_compare);
        }
    }

private:
    static std::vector<Site> build_sites(const Point* input, std::size_t count,
                                         Frame* frame) {
        double min_x = std::numeric_limits<double>::infinity();
        double min_y = std::numeric_limits<double>::infinity();
        double max_x = -std::numeric_limits<double>::infinity();
        double max_y = -std::numeric_limits<double>::infinity();
        for (std::size_t i = 0; i < count; ++i) {
            const Point& point = input[i];
            min_x = std::min(min_x, point.x);
            min_y = std::min(min_y, point.y);
            max_x = std::max(max_x, point.x);
            max_y = std::max(max_y, point.y);
        }
        frame->origin_x = min_x;
        frame->origin_y = min_y;
        frame->bbox_min_x = 0.0;
        frame->bbox_min_y = 0.0;
        frame->bbox_max_x = max_x - min_x;
        frame->bbox_max_y = max_y - min_y;
        frame->cover_all_radius = 0.5 * std::hypot(frame->bbox_max_x, frame->bbox_max_y);

        std::vector<std::size_t> order(count);
        std::iota(order.begin(), order.end(), std::size_t{0});
        std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
            const Point& pa = input[a];
            const Point& pb = input[b];
            if (pa.x != pb.x) return pa.x < pb.x;
            return pa.y < pb.y;
        });

        std::vector<Site> sites;
        sites.reserve(count);
        KahanSum total;
        std::uint64_t total_points = 0;
        for (std::size_t i = 0; i < order.size();) {
            std::size_t j = i + 1;
            const double x = input[order[i]].x;
            const double y = input[order[i]].y;
            KahanSum group_weight;
            std::uint64_t group_count = 0;
            group_weight.add(input[order[i]].weight);
            group_count = 1;
            while (j < order.size() && input[order[j]].x == x &&
                   input[order[j]].y == y) {
                group_weight.add(input[order[j]].weight);
                ++group_count;
                ++j;
            }
            Site site;
            site.abs_x = (x == 0.0 ? 0.0 : x);
            site.abs_y = (y == 0.0 ? 0.0 : y);
            site.x = site.abs_x - min_x;
            site.y = site.abs_y - min_y;
            site.weight = group_weight.value();
            site.count = group_count;
            sites.push_back(site);
            total.add(site.weight);
            total_points += group_count;
            i = j;
        }
        frame->total_weight = total.value();
        frame->total_count = total_points;
        return sites;
    }
};

struct Best {
    double cx = 0.0;
    double cy = 0.0;
    double weight = -1.0;
    std::uint64_t count = 0;
    bool valid = false;
};

void consider(Best& best, const Tree& tree, double cx, double cy, double radius) {
    Coverage coverage = tree.evaluate(cx, cy, radius);
    if (!best.valid || coverage.weight > best.weight + 1e-15 * std::max(1.0, best.weight)) {
        best = {cx, cy, coverage.weight, coverage.count, true};
    } else if (std::abs(coverage.weight - best.weight) <=
               1e-14 * std::max(1.0, best.weight)) {
        if (cx < best.cx || (cx == best.cx && cy < best.cy)) {
            best = {cx, cy, coverage.weight, coverage.count, true};
        }
    }
}

struct Event {
    double angle;
    double delta;
    int kind;
};

void angular_sweep_anchors(const Frame& frame, double radius,
                           const std::vector<std::uint32_t>& anchors,
                           Best& best,
                           std::size_t work_budget =
                               std::numeric_limits<std::size_t>::max()) {
    const Tree& tree = frame.tree;
    std::vector<std::uint32_t> neighbors;
    std::vector<Event> events;
    std::size_t pair_work = 0;

    for (std::uint32_t anchor : anchors) {
        const Site& pivot = tree.sites[anchor];
        consider(best, tree, pivot.x, pivot.y, radius);

        neighbors.clear();
        tree.collect_within(pivot.x, pivot.y, 2.0 * radius, neighbors);
        pair_work += neighbors.size();
        if (pair_work > work_budget) break;
        events.clear();
        events.reserve(neighbors.size() * 2);

        KahanSum sweep;
        sweep.add(pivot.weight);
        double best_angle = 0.0;
        double best_sweep = -1.0;

        for (std::uint32_t neighbor_id : neighbors) {
            if (neighbor_id == anchor) continue;
            const Site& other = tree.sites[neighbor_id];
            const double dx = other.x - pivot.x;
            const double dy = other.y - pivot.y;
            const double distance = std::hypot(dx, dy);
            const double reach = 2.0 * radius;
            if (!(distance <= reach + 128.0 * std::numeric_limits<double>::epsilon() *
                                              std::max(1.0, reach))) {
                continue;
            }
            double phi = std::atan2(dy, dx);
            if (phi < 0.0) phi += kTwoPi;
            double ratio = distance / reach;
            ratio = std::max(0.0, std::min(1.0, ratio));
            const double alpha = std::acos(ratio);
            const double left = phi - alpha;
            const double right = phi + alpha;
            const double start = std::fmod(left + kTwoPi, kTwoPi);
            const double end = std::fmod(right + kTwoPi, kTwoPi);
            if (left >= 0.0 && right < kTwoPi) {
                events.push_back({left, other.weight, 0});
                events.push_back({right, -other.weight, 1});
            } else {
                events.push_back({0.0, other.weight, 0});
                events.push_back({end, -other.weight, 1});
                events.push_back({start, other.weight, 0});
                events.push_back({kTwoPi, -other.weight, 1});
            }
        }

        std::sort(events.begin(), events.end(), [](const Event& a, const Event& b) {
            if (a.angle != b.angle) return a.angle < b.angle;
            return a.kind < b.kind;
        });

        std::size_t i = 0;
        while (i < events.size()) {
            const double angle = events[i].angle;
            while (i < events.size() && events[i].angle == angle &&
                   events[i].kind == 0) {
                sweep.add(events[i].delta);
                ++i;
            }
            const double score = sweep.value();
            if (score > best_sweep + 1e-15 * std::max(1.0, best_sweep)) {
                best_sweep = score;
                best_angle = angle;
            } else if (std::abs(score - best_sweep) <=
                       1e-14 * std::max(1.0, best_sweep) && angle < best_angle) {
                best_angle = angle;
            }
            while (i < events.size() && events[i].angle == angle &&
                   events[i].kind == 1) {
                sweep.add(events[i].delta);
                ++i;
            }
        }

        const double cosine = std::cos(best_angle);
        const double sine = std::sin(best_angle);
        const double cx = pivot.x + radius * cosine;
        const double cy = pivot.y + radius * sine;
        consider(best, tree, cx, cy, radius);
    }
}

Best solve_angular(const Frame& frame, double radius) {
    Best best;
    std::vector<std::uint32_t> anchors(frame.tree.sites.size());
    std::iota(anchors.begin(), anchors.end(), std::uint32_t{0});
    angular_sweep_anchors(frame, radius, anchors, best);
    return best;
}

void refine_local_angular(const Frame& frame, double radius, Best& best) {
    if (!best.valid) return;
    const Tree& tree = frame.tree;
    std::vector<std::uint32_t> covered;
    tree.collect_within(best.cx, best.cy, radius, covered);
    if (covered.empty()) return;
    if (covered.size() > 8192) return;

    const char* cap_env = std::getenv("WD_LOCAL_ANCHORS");
    const std::size_t anchor_cap = cap_env ? static_cast<std::size_t>(
        std::max(1, std::atoi(cap_env))) : 64;
    const char* budget_env = std::getenv("WD_ANGULAR_BUDGET");
    const std::size_t work_budget = budget_env ? static_cast<std::size_t>(
        std::max(1, std::atoi(budget_env))) : 3'000'000;

    std::vector<std::uint32_t> anchors = std::move(covered);
    if (anchors.size() > anchor_cap) {
        std::vector<std::pair<double, std::uint32_t>> distances;
        distances.reserve(anchors.size());
        for (std::uint32_t id : anchors) {
            const Site& site = tree.sites[id];
            const double dx = site.x - best.cx;
            const double dy = site.y - best.cy;
            distances.emplace_back(std::hypot(dx, dy), id);
        }
        std::nth_element(distances.begin(), distances.begin() + anchor_cap,
                         distances.end(),
                         [](const auto& a, const auto& b) { return a.first > b.first; });
        anchors.clear();
        anchors.reserve(anchor_cap);
        for (std::size_t i = 0; i < anchor_cap; ++i) anchors.push_back(distances[i].second);
    }
    angular_sweep_anchors(frame, radius, anchors, best, work_budget);
}

void refine_pattern_search(const Frame& frame, double radius, Best& best) {
    if (!best.valid) return;
    const Tree& tree = frame.tree;
    const double scales[] = {1.0, 0.5, 0.25, 0.125, 0.0625};
    for (double scale : scales) {
        const double step = radius * scale;
        Best next = best;
        for (int ix = -1; ix <= 1; ++ix) {
            for (int iy = -1; iy <= 1; ++iy) {
                if (ix == 0 && iy == 0) continue;
                consider(next, tree, best.cx + ix * step,
                         best.cy + iy * step, radius);
            }
        }
        best = next;
    }
}

struct Box {
    double x0, y0, x1, y1;
};

struct BoxEntry {
    double upper;
    Box box;
    int depth;
};

struct BoxCompare {
    bool operator()(const BoxEntry& a, const BoxEntry& b) const {
        if (a.upper != b.upper) return a.upper < b.upper;
        return a.depth < b.depth;
    }
};

double box_neighbor_upper(const Tree& tree, const Box& box, double radius) {
    KahanSum upper;
    std::vector<int> stack;
    stack.push_back(tree.root);
    const double radius_sq = radius * radius;
    const double eps_sq = 256.0 * std::numeric_limits<double>::epsilon() *
                          std::max(1.0, radius_sq);

    while (!stack.empty()) {
        const int node_id = stack.back();
        stack.pop_back();
        const Node& node = tree.nodes[node_id];

        double dx = 0.0;
        double dy = 0.0;
        if (node.max_x < box.x0) dx = box.x0 - node.max_x;
        else if (node.min_x > box.x1) dx = node.min_x - box.x1;
        if (node.max_y < box.y0) dy = box.y0 - node.max_y;
        else if (node.min_y > box.y1) dy = node.min_y - box.y1;
        if (dx * dx + dy * dy > radius_sq + eps_sq) continue;

        double worst_corner_sq = 0.0;
        const double corner_x[2] = {node.min_x, node.max_x};
        const double corner_y[2] = {node.min_y, node.max_y};
        for (double px : corner_x) {
            for (double py : corner_y) {
                const double qx = std::max(box.x0, std::min(box.x1, px));
                const double qy = std::max(box.y0, std::min(box.y1, py));
                const double cx = px - qx;
                const double cy = py - qy;
                worst_corner_sq = std::max(worst_corner_sq, cx * cx + cy * cy);
            }
        }
        if (worst_corner_sq <= radius_sq + eps_sq) {
            upper.add(node.weight);
            continue;
        }

        if (node.left < 0) {
            for (std::uint32_t i = node.begin; i < node.end; ++i) {
                const Site& site = tree.sites[i];
                double px = 0.0;
                double py = 0.0;
                if (site.x < box.x0) px = box.x0 - site.x;
                else if (site.x > box.x1) px = site.x - box.x1;
                if (site.y < box.y0) py = box.y0 - site.y;
                else if (site.y > box.y1) py = site.y - box.y1;
                if (px * px + py * py <= radius_sq + eps_sq) {
                    upper.add(site.weight);
                }
            }
        } else {
            stack.push_back(node.left);
            stack.push_back(node.right);
        }
    }
    return upper.value();
}

void add_structural_seeds(const Frame& frame, double radius, Best& best) {
    const Tree& tree = frame.tree;
    const std::size_t heavy_limit = std::min<std::size_t>(
        frame.heavy_indices.size(),
        std::max<std::size_t>(1, static_cast<std::size_t>(
            std::atoi(std::getenv("WD_HEAVY") ? std::getenv("WD_HEAVY") : "16"))));
    for (std::size_t i = 0; i < heavy_limit; ++i) {
        const Site& site = tree.sites[frame.heavy_indices[i]];
        consider(best, tree, site.x, site.y, radius);
    }

    struct VisitState {
        int node_id;
    };
    std::vector<VisitState> stack;
    stack.push_back({tree.root});
    struct SeedCandidate {
        double x;
        double y;
        double weight;
    };
    std::vector<SeedCandidate> scale_seeds;
    const double scale_limit = 2.0 * radius;
    while (!stack.empty()) {
        const VisitState state = stack.back();
        stack.pop_back();
        const Node& node = tree.nodes[state.node_id];
        if (node.left < 0) continue;
        const double range = std::max(node.max_x - node.min_x,
                                      node.max_y - node.min_y);
        if (range <= scale_limit) {
            scale_seeds.push_back({node.centroid_x, node.centroid_y, node.weight});
            scale_seeds.push_back({0.5 * (node.min_x + node.max_x),
                                   0.5 * (node.min_y + node.max_y), node.weight});
            continue;
        }
        stack.push_back({node.left});
        stack.push_back({node.right});
    }
    std::sort(scale_seeds.begin(), scale_seeds.end(),
              [](const SeedCandidate& a, const SeedCandidate& b) {
                  if (a.weight != b.weight) return a.weight > b.weight;
                  if (a.x != b.x) return a.x < b.x;
                  return a.y < b.y;
              });
    const std::size_t scale_top = std::max<std::size_t>(1, static_cast<std::size_t>(
        std::atoi(std::getenv("WD_SCALE_TOP") ? std::getenv("WD_SCALE_TOP") : "48")));
    const std::size_t scale_evaluate = std::min(scale_seeds.size(), scale_top);
    for (std::size_t i = 0; i < scale_evaluate; ++i) {
        consider(best, tree, scale_seeds[i].x, scale_seeds[i].y, radius);
    }
    if (std::getenv("WD_SEED_DEBUG") != nullptr) {
        std::fprintf(stderr, "WD_SEEDS R=%.17g heavy=%zu scale_nodes=%zu evaluated=%zu\n",
                     radius, heavy_limit, scale_seeds.size() / 2, scale_evaluate);
    }
}

Best solve_branch_bound(const Frame& frame, double radius,
                        const SolveOptions& options, bool candidate_only = false) {
    const Tree& tree = frame.tree;
    Best best;

    const double center_x = 0.5 * (frame.bbox_min_x + frame.bbox_max_x);
    const double center_y = 0.5 * (frame.bbox_min_y + frame.bbox_max_y);
    consider(best, tree, center_x, center_y, radius);
    consider(best, tree, frame.bbox_min_x, frame.bbox_min_y, radius);
    consider(best, tree, frame.bbox_max_x, frame.bbox_max_y, radius);
    consider(best, tree, frame.bbox_min_x, frame.bbox_max_y, radius);
    consider(best, tree, frame.bbox_max_x, frame.bbox_min_y, radius);
    add_structural_seeds(frame, radius, best);
    if (std::getenv("WD_ADVANCED_REFINE") != nullptr) {
        if (std::getenv("WD_NO_PATTERN") == nullptr) {
            refine_pattern_search(frame, radius, best);
        }
        if (std::getenv("WD_NO_REFINE") == nullptr) {
            refine_local_angular(frame, radius, best);
        }
    }
    if (candidate_only) return best;

    std::priority_queue<BoxEntry, std::vector<BoxEntry>, BoxCompare> queue;
    Box root{frame.bbox_min_x - radius, frame.bbox_min_y - radius,
            frame.bbox_max_x + radius, frame.bbox_max_y + radius};
    queue.push({frame.total_weight, root, 0});

    const double certificate_tolerance =
        static_cast<double>(options.relative_tolerance) *
        std::max(1.0, static_cast<double>(frame.total_weight));
    const std::size_t max_boxes = 12000;
    std::size_t processed = 0;

    while (!queue.empty() && processed < max_boxes) {
        BoxEntry entry = queue.top();
        queue.pop();
        ++processed;
        if (entry.upper <= best.weight + certificate_tolerance) continue;

        const Box& box = entry.box;
        const double mx = 0.5 * (box.x0 + box.x1);
        const double my = 0.5 * (box.y0 + box.y1);
        consider(best, tree, mx, my, radius);

        if (entry.depth >= 48) continue;
        const double hx = 0.5 * (box.x1 - box.x0);
        const double hy = 0.5 * (box.y1 - box.y0);
        if (hx <= 0.0 || hy <= 0.0) continue;

        for (int ix = 0; ix < 2; ++ix) {
            for (int iy = 0; iy < 2; ++iy) {
                Box child{ix == 0 ? box.x0 : mx,
                          iy == 0 ? box.y0 : my,
                          ix == 0 ? mx : box.x1,
                          iy == 0 ? my : box.y1};
                const double upper = box_neighbor_upper(tree, child, radius);
                if (upper > best.weight + certificate_tolerance) {
                    queue.push({upper, child, entry.depth + 1});
                }
            }
        }
    }

    if (queue.empty() || processed >= max_boxes) {
        return best;
    }
    return best;
}

DiskResult make_result(const Frame& frame, const Best& best, double radius,
                       const SolveOptions& options) {
    DiskResult result;
    result.unique_count = static_cast<std::size_t>(frame.tree.sites.size());

    double base_x = static_cast<double>(frame.origin_x + best.cx);
    double base_y = static_cast<double>(frame.origin_y + best.cy);
    double axis_x[3];
    double axis_y[3];
    axis_x[1] = base_x;
    axis_y[1] = base_y;
    double up_x = base_x;
    double down_x = base_x;
    double up_y = base_y;
    double down_y = base_y;
    for (int step = 1; step <= 1; ++step) {
        up_x = std::nextafter(up_x, std::numeric_limits<double>::infinity());
        down_x = std::nextafter(down_x, -std::numeric_limits<double>::infinity());
        up_y = std::nextafter(up_y, std::numeric_limits<double>::infinity());
        down_y = std::nextafter(down_y, -std::numeric_limits<double>::infinity());
        axis_x[1 + step] = up_x;
        axis_x[1 - step] = down_x;
        axis_y[1 + step] = up_y;
        axis_y[1 - step] = down_y;
    }

    double best_output_x = base_x;
    double best_output_y = base_y;
    double best_relative_x = base_x - frame.origin_x;
    double best_relative_y = base_y - frame.origin_y;
    Coverage best_coverage =
        frame.tree.evaluate(best_relative_x, best_relative_y, radius);

    for (double candidate_x : axis_x) {
        for (double candidate_y : axis_y) {
            const double relative_x = candidate_x - frame.origin_x;
            const double relative_y = candidate_y - frame.origin_y;
            const Coverage coverage =
                frame.tree.evaluate(relative_x, relative_y, radius);
            const double weight_scale = std::max(1.0, std::max(
                std::abs(coverage.weight), std::abs(best_coverage.weight)));
            const bool better =
                coverage.weight > best_coverage.weight + 1e-15 * weight_scale;
            const bool tie_lex =
                std::abs(coverage.weight - best_coverage.weight) <=
                    1e-14 * weight_scale &&
                (candidate_x < best_output_x ||
                 (candidate_x == best_output_x && candidate_y < best_output_y));
            if (better || tie_lex) {
                best_coverage = coverage;
                best_output_x = candidate_x;
                best_output_y = candidate_y;
                best_relative_x = relative_x;
                best_relative_y = relative_y;
            }
        }
    }

    result.center_x = best_output_x;
    result.center_y = best_output_y;
    result.weight = static_cast<long double>(best_coverage.weight);
    result.point_count = best_coverage.count;
    (void)radius;

    if (options.keep_indices && frame.points != nullptr) {
        result.covered_indices.clear();
        for (std::size_t i = 0; i < frame.point_count; ++i) {
            const Point& point = frame.points[i];
            const double dx = (point.x - frame.origin_x) - best_relative_x;
            const double dy = (point.y - frame.origin_y) - best_relative_y;
            const double scale = std::max(1.0, std::max(std::abs(dx), std::abs(dy)));
            const double tolerance = 128.0 * std::numeric_limits<double>::epsilon() *
                                     scale * scale;
            if (dx * dx + dy * dy <= radius * radius + tolerance) {
                result.covered_indices.push_back(i);
            }
        }
    }
    return result;
}

DiskResult solve_frame(const Frame& frame, double radius,
                     const SolveOptions& options) {
    if (radius == 0.0) {
        Best best;
        const Site* chosen = nullptr;
        for (const Site& site : frame.tree.sites) {
            Coverage coverage{site.weight, site.count};
            if (!best.valid || coverage.weight > best.weight + 1e-15) {
                best = {site.x, site.y, site.weight, site.count, true};
                chosen = &site;
            } else if (std::abs(coverage.weight - best.weight) <= 1e-14 *
                                                   std::max(1.0, best.weight)) {
                const double ax = site.abs_x - frame.origin_x;
                const double ay = site.abs_y - frame.origin_y;
                if (ax < best.cx || (ax == best.cx && ay < best.cy)) {
                    best = {site.x, site.y, site.weight, site.count, true};
                    chosen = &site;
                }
            }
        }
        DiskResult result;
        result.center_x = chosen->abs_x;
        result.center_y = chosen->abs_y;
        result.weight = static_cast<long double>(chosen->weight);
        result.point_count = chosen->count;
        result.unique_count = frame.tree.sites.size();
        if (options.keep_indices && frame.points != nullptr) {
            for (std::size_t i = 0; i < frame.point_count; ++i) {
                const Point& point = frame.points[i];
                if (point.x == chosen->abs_x && point.y == chosen->abs_y) {
                    result.covered_indices.push_back(i);
                }
            }
        }
        return result;
    }

    if (radius >= frame.cover_all_radius) {
        Best best{0.5 * (frame.bbox_min_x + frame.bbox_max_x),
                  0.5 * (frame.bbox_min_y + frame.bbox_max_y),
                  frame.total_weight, frame.total_count, true};
        Coverage actual = frame.tree.evaluate(best.cx, best.cy, radius);
        if (actual.count == frame.total_count) {
            best.weight = actual.weight;
            best.count = actual.count;
            return make_result(frame, best, radius, options);
        }
    }

    Best best;
    const std::size_t unique = frame.tree.sites.size();
    if (unique <= options.exact_unique_limit) {
        best = solve_angular(frame, radius);
    } else {
        best = solve_branch_bound(frame, radius, options, /*candidate_only=*/true);
    }

    return make_result(frame, best, radius, options);
}

}  // namespace

std::vector<DiskResult> solve_radii(const std::vector<Point>& points,
                                     const std::vector<double>& radii,
                                     const SolveOptions& options) {
    return solve_radii(points.data(), points.size(), radii.data(), radii.size(), options);
}

std::vector<DiskResult> solve_radii(const Point* points, std::size_t point_count,
                                     const double* radii, std::size_t radius_count,
                                     const SolveOptions& options) {
    if (point_count == 0 || points == nullptr) {
        throw InvalidInputError("weighted_disk: point set must not be empty");
    }
    for (std::size_t i = 0; i < point_count; ++i) {
        const Point& point = points[i];
        if (!std::isfinite(point.x) || !std::isfinite(point.y) ||
            !std::isfinite(point.weight)) {
            throw InvalidInputError("weighted_disk: coordinates and weights must be finite");
        }
        if (point.weight < 0.0) {
            throw InvalidInputError("weighted_disk: negative weights are not supported");
        }
    }
    for (std::size_t i = 0; i < radius_count; ++i) {
        const double radius = radii[i];
        if (!std::isfinite(radius)) {
            throw InvalidInputError("weighted_disk: radius must be finite");
        }
        if (radius < 0.0) {
            throw InvalidInputError("weighted_disk: radius must be non-negative");
        }
    }

    Frame frame(points, point_count);
    std::vector<DiskResult> results;
    results.reserve(radius_count);
    for (std::size_t i = 0; i < radius_count; ++i) {
        results.push_back(solve_frame(frame, radii[i], options));
    }
    return results;
}

DiskResult solve_radius(const std::vector<Point>& points, double radius,
                        const SolveOptions& options) {
    return solve_radii(points.data(), points.size(), &radius, 1, options)[0];
}

VerificationReport verify_disk(const std::vector<Point>& points, double radius,
                               double center_x, double center_y,
                               long double reported_weight,
                               std::uint64_t reported_count) {
    return verify_disk(points.data(), points.size(), radius, center_x, center_y,
                       reported_weight, reported_count);
}

VerificationReport verify_disk(const Point* points, std::size_t point_count,
                               double radius, double center_x, double center_y,
                               long double reported_weight,
                               std::uint64_t reported_count) {
    VerificationReport report;
    if (point_count == 0 || points == nullptr || !std::isfinite(radius) || radius < 0.0 ||
        !std::isfinite(center_x) || !std::isfinite(center_y)) {
        return report;
    }
    double min_x = std::numeric_limits<double>::infinity();
    double min_y = std::numeric_limits<double>::infinity();
    for (std::size_t i = 0; i < point_count; ++i) {
        const Point& point = points[i];
        if (!std::isfinite(point.x) || !std::isfinite(point.y) ||
            !std::isfinite(point.weight) || point.weight < 0.0) {
            return report;
        }
        min_x = std::min(min_x, point.x);
        min_y = std::min(min_y, point.y);
    }
    const double cx = center_x - min_x;
    const double cy = center_y - min_y;
    KahanSum weight;
    std::uint64_t count = 0;
    double max_covered_excess = -std::numeric_limits<double>::infinity();
    for (std::size_t i = 0; i < point_count; ++i) {
        const Point& point = points[i];
        const double dx = (point.x - min_x) - cx;
        const double dy = (point.y - min_y) - cy;
        const double distance = std::hypot(dx, dy);
        const double excess = distance - radius;
        const double distance_tolerance =
            128.0 * std::numeric_limits<double>::epsilon() *
            std::max({1.0, radius, std::abs(dx), std::abs(dy)});
        if (distance <= radius + distance_tolerance) {
            weight.add(point.weight);
            ++count;
            if (excess > max_covered_excess) {
                max_covered_excess = excess;
                report.violating_index = i;
            }
        }
    }
    const double reported = static_cast<double>(reported_weight);
    const double recomputed = weight.value();
    const double weight_scale = std::max(1.0, std::max(std::abs(reported),
                                                       std::abs(recomputed)));
    const bool count_matches = count == reported_count;
    const bool weight_matches =
        std::abs(reported - recomputed) <= 1e-12 * weight_scale;
    const bool geometry_ok =
        max_covered_excess <=
        128.0 * std::numeric_limits<double>::epsilon() * std::max(1.0, radius);
    report.valid = count_matches && weight_matches && geometry_ok;
    report.reported_weight = reported_weight;
    report.recomputed_weight = static_cast<long double>(weight.value());
    report.reported_count = reported_count;
    report.recomputed_count = count;
    report.max_excess = std::max(0.0, max_covered_excess);
    if (report.valid) report.violating_index = static_cast<std::size_t>(-1);
    return report;
}

struct BatchSolver::Impl {
    std::vector<Point> owned_points;
    Frame frame;
    SolveOptions options;

    Impl(const std::vector<Point>& points, const SolveOptions& options_)
        : owned_points(points),
          frame(owned_points.data(), owned_points.size()),
          options(options_) {}
};

BatchSolver::BatchSolver(const std::vector<Point>& points,
                         const SolveOptions& options)
    : impl_(std::make_unique<Impl>(points, options)) {}

BatchSolver::~BatchSolver() = default;
BatchSolver::BatchSolver(BatchSolver&&) noexcept = default;
BatchSolver& BatchSolver::operator=(BatchSolver&&) noexcept = default;

std::vector<DiskResult> BatchSolver::solve(
        const std::vector<double>& radii) const {
    if (impl_->owned_points.empty()) {
        throw InvalidInputError("weighted_disk: point set must not be empty");
    }
    for (const Point& point : impl_->owned_points) {
        if (!std::isfinite(point.x) || !std::isfinite(point.y) ||
            !std::isfinite(point.weight) || point.weight < 0.0) {
            throw InvalidInputError("weighted_disk: invalid point value");
        }
    }
    for (double radius : radii) {
        if (!std::isfinite(radius) || radius < 0.0) {
            throw InvalidInputError("weighted_disk: invalid radius");
        }
    }
    std::vector<DiskResult> results;
    results.reserve(radii.size());
    for (double radius : radii) {
        results.push_back(solve_frame(impl_->frame, radius, impl_->options));
    }
    return results;
}

DiskResult BatchSolver::solve(double radius) const {
    if (!std::isfinite(radius) || radius < 0.0) {
        throw InvalidInputError("weighted_disk: invalid radius");
    }
    return solve_frame(impl_->frame, radius, impl_->options);
}

}  // namespace wd
