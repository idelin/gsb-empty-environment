#include "msum/exact_minkowski.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <utility>

namespace msum {
namespace {

constexpr double kTwoPi = 6.283185307179586476925286766559005768;
constexpr std::size_t kConeBins = 512;

struct XY {
    double x = 0.0;
    double y = 0.0;
};

inline double cross(XY a, XY b) noexcept {
    return a.x * b.y - a.y * b.x;
}

inline double dot(XY a, XY b) noexcept {
    return a.x * b.x + a.y * b.y;
}

inline XY operator+(XY a, XY b) noexcept { return {a.x + b.x, a.y + b.y}; }
inline XY operator-(XY a, XY b) noexcept { return {a.x - b.x, a.y - b.y}; }

inline bool finite(XY p) noexcept {
    return std::isfinite(p.x) && std::isfinite(p.y);
}

inline bool lex_less(XY a, XY b) noexcept {
    return a.x < b.x || (a.x == b.x && a.y < b.y);
}

inline bool lex_equal(XY a, XY b) noexcept { return a.x == b.x && a.y == b.y; }

inline void two_sum(double a, double b, double& x, double& y) noexcept {
    const double s = a + b;
    const double bb = s - a;
    const double err = (a - (s - bb)) + (b - bb);
    x = s;
    y = err;
}

inline void two_diff(double a, double b, double& x, double& y) noexcept {
    const double d = a - b;
    const double bb = a - d;
    const double err = (a - (d + bb)) + (bb - b);
    x = d;
    y = err;
}

inline void two_product(double a, double b, double& x, double& y) noexcept {
    const double p = a * b;
    y = std::fma(a, b, -p);
    x = p;
}

// The following tiny expansion operations are a self-contained implementation
// of exact non-overlapping floating-point expansions.  They are used only when
// a fast determinant is certified as inconclusive.
std::size_t grow_expansion(const double* e, std::size_t elen, double b,
                           double* h) noexcept {
    double q = b;
    for (std::size_t i = 0; i < elen; ++i) {
        double qnew;
        double hh;
        two_sum(q, e[i], qnew, hh);
        h[i] = hh;
        q = qnew;
    }
    h[elen] = q;
    return elen + 1;
}

std::size_t expansion_sum(const double* e, std::size_t elen, const double* f,
                          std::size_t flen, double* h) noexcept {
    // Inputs are non-overlapping and increasing.  This is fast_expansion_sum_
    // zeroelim specialized to the small sizes used by orient2d.
    std::size_t ei = 0;
    std::size_t fi = 0;
    double enow = e[0];
    double fnow = f[0];
    std::size_t hlen = 0;
    if ((fnow > enow) == (fnow > -enow)) {
        enow = e[0];
        fi = 1;
    } else {
        enow = f[0];
        ei = 1;
    }
    if (ei < elen && fi < flen) {
        if ((e[ei] > f[fi]) == (e[ei] > -f[fi])) {
            fnow = f[fi++];
        } else {
            fnow = e[ei++];
        }
    } else if (ei < elen) {
        fnow = e[ei++];
    } else if (fi < flen) {
        fnow = f[fi++];
    } else {
        h[0] = enow;
        return 1;
    }

    double q;
    double hh;
    two_sum(enow, fnow, q, hh);
    if (hh != 0.0) {
        h[hlen++] = hh;
    }

    while (ei < elen && fi < flen) {
        double nnow;
        if ((e[ei] > f[fi]) == (e[ei] > -f[fi])) {
            nnow = f[fi++];
        } else {
            nnow = e[ei++];
        }
        two_sum(q, nnow, q, hh);
        if (hh != 0.0) {
            h[hlen++] = hh;
        }
    }
    while (ei < elen) {
        two_sum(q, e[ei++], q, hh);
        if (hh != 0.0) {
            h[hlen++] = hh;
        }
    }
    while (fi < flen) {
        two_sum(q, f[fi++], q, hh);
        if (hh != 0.0) {
            h[hlen++] = hh;
        }
    }
    if (q != 0.0 || hlen == 0) {
        h[hlen++] = q;
    }
    return hlen;
}

std::size_t expansion_product(const double* e, std::size_t elen,
                              const double* f, std::size_t flen,
                              double* h) noexcept {
    double acc[32];
    double tmp[32];
    std::size_t acc_len = 1;
    acc[0] = 0.0;
    for (std::size_t i = 0; i < elen; ++i) {
        for (std::size_t j = 0; j < flen; ++j) {
            double ph;
            double pl;
            two_product(e[i], f[j], ph, pl);
            if (pl != 0.0) {
                acc_len = grow_expansion(acc, acc_len, pl, tmp);
                std::memcpy(acc, tmp, acc_len * sizeof(double));
            }
            acc_len = grow_expansion(acc, acc_len, ph, tmp);
            std::memcpy(acc, tmp, acc_len * sizeof(double));
        }
    }
    std::memcpy(h, acc, acc_len * sizeof(double));
    return acc_len;
}

int sign_of_expansion(const double* e, std::size_t n) noexcept {
    for (std::size_t i = n; i > 0; --i) {
        if (e[i - 1] > 0.0) {
            return 1;
        }
        if (e[i - 1] < 0.0) {
            return -1;
        }
    }
    return 0;
}

int exact_orient(XY a, XY b, XY c) noexcept {
    double ax[2];
    double ay[2];
    double bx[2];
    double by[2];
    two_diff(a.x, c.x, bx[0], bx[1]);
    two_diff(b.y, c.y, ay[0], ay[1]);
    two_diff(a.y, c.y, by[0], by[1]);
    two_diff(b.x, c.x, ax[0], ax[1]);

    double p1[32];
    double p2[32];
    double sum[64];
    const std::size_t n1 = expansion_product(bx, 2, ay, 2, p1);
    const std::size_t n2 = expansion_product(by, 2, ax, 2, p2);
    for (std::size_t i = 0; i < n2; ++i) {
        p2[i] = -p2[i];
    }
    const std::size_t ns = expansion_sum(p1, n1, p2, n2, sum);
    return sign_of_expansion(sum, ns);
}

inline int orient(XY a, XY b, XY c) noexcept {
    const double left = (a.x - c.x) * (b.y - c.y);
    const double right = (a.y - c.y) * (b.x - c.x);
    const double det = left - right;
    const double detsum = std::fabs(left) + std::fabs(right);
    constexpr double errbound = 3.3306690738754716e-16;
    if (detsum == 0.0) {
        return 0;
    }
    if (std::fabs(det) >= errbound * detsum) {
        return det > 0.0 ? 1 : -1;
    }
    return exact_orient(a, b, c);
}

bool point_on_segment(XY p, XY a, XY b, double eps) noexcept {
    if (orient(a, b, p) != 0) {
        return false;
    }
    return std::min(a.x, b.x) - eps <= p.x && p.x <= std::max(a.x, b.x) + eps &&
           std::min(a.y, b.y) - eps <= p.y && p.y <= std::max(a.y, b.y) + eps;
}

double cross_dd(XY a, XY b) noexcept {
    double ph;
    double pl;
    double qh;
    double ql;
    two_product(a.x, b.y, ph, pl);
    two_product(a.y, b.x, qh, ql);
    double s;
    double e;
    two_diff(ph, qh, s, e);
    double t;
    double u;
    two_sum(e, pl, t, u);
    double v;
    double w;
    two_sum(t, -ql, v, w);
    return s + (v + (u + w));
}

struct InputContour {
    XY* pts = nullptr;
    std::size_t count = 0;
    std::size_t capacity = 0;
    double signed_area = 0.0;
    double abs_area = 0.0;
    double minx = 0.0;
    double maxx = 0.0;
    double miny = 0.0;
    double maxy = 0.0;
    int kind = 0; // 0 empty, 1 point, 2 open segment, 3 closed area loop
    int depth = 0;
    int parent = -1;
};

struct Segment {
    XY a;
    XY b;
    int multiplicity = 1;
    std::uint32_t tag = 0;
};

struct Cut {
    std::uint32_t segment = 0;
    double t = 0.0;
    XY p;
};

struct PointRef {
    XY p;
};

struct ArrSegment {
    XY a;
    XY b;
    std::uint32_t u = 0;
    std::uint32_t v = 0;
    int multiplicity = 1;
    bool vertical = false;
};

struct Event {
    double x = 0.0;
    std::uint32_t segment = 0;
    std::uint8_t type = 0; // 0 end, 1 start, 2 midpoint
};

struct EmitEdge {
    std::uint32_t u = 0;
    std::uint32_t v = 0;
};

struct OutLoop {
    std::uint32_t start = 0;
    std::uint32_t count = 0;
    double area = 0.0;
    double perimeter = 0.0;
    int depth = 0;
    int parent = -1;
    int component = -1;
    bool hole = false;
};

struct EdgeAngle {
    std::uint32_t u = 0;
    std::uint32_t v = 0;
    std::uint32_t edge = 0;
};

struct ConeEntry {
    std::uint32_t vertex = 0;
    std::uint32_t bin = 0;
};

inline bool angle_half(XY d) noexcept {
    return d.y > 0.0 || (d.y == 0.0 && d.x >= 0.0);
}

inline bool angle_less(XY a, XY b) noexcept {
    const bool ha = angle_half(a);
    const bool hb = angle_half(b);
    if (ha != hb) {
        return ha;
    }
    const int c = orient({0.0, 0.0}, a, b);
    if (c != 0) {
        return c > 0;
    }
    return dot(a, a) < dot(b, b);
}

inline bool angle_equal(XY a, XY b) noexcept {
    return orient({0.0, 0.0}, a, b) == 0 && dot(a, b) >= 0.0;
}

double polygon_area_signed(const XY* p, std::size_t n) noexcept {
    if (n < 3) {
        return 0.0;
    }
    double sum = 0.0;
    double comp = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        const XY prev = p[(i + n - 1) % n];
        const XY cur = p[i];
        const double term = prev.x * cur.y - prev.y * cur.x;
        const double y = term - comp;
        const double t = sum + y;
        comp = (t - sum) - y;
        sum = t;
    }
    return sum * 0.5;
}

double polygon_perimeter(const XY* p, std::size_t n) noexcept {
    double sum = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        const XY a = p[i];
        const XY b = p[(i + 1) % n];
        sum += std::hypot(b.x - a.x, b.y - a.y);
    }
    return sum;
}

bool point_in_loop(XY p, const XY* loop, std::size_t n) noexcept {
    int winding = 0;
    for (std::size_t i = 0; i < n; ++i) {
        XY a = loop[i];
        XY b = loop[(i + 1) % n];
        if (a.y <= p.y) {
            if (b.y > p.y && orient(a, b, p) > 0) {
                ++winding;
            }
        } else if (b.y <= p.y && orient(a, b, p) < 0) {
            --winding;
        }
    }
    return winding != 0;
}

enum class SegRelation : std::uint8_t { none, touch, cross, overlap };

SegRelation segment_relation(XY a, XY b, XY c, XY d) noexcept {
    if (std::max(a.x, b.x) < std::min(c.x, d.x) ||
        std::max(c.x, d.x) < std::min(a.x, b.x) ||
        std::max(a.y, b.y) < std::min(c.y, d.y) ||
        std::max(c.y, d.y) < std::min(a.y, b.y)) {
        return SegRelation::none;
    }
    const int o1 = orient(a, b, c);
    const int o2 = orient(a, b, d);
    const int o3 = orient(c, d, a);
    const int o4 = orient(c, d, b);
    if (o1 == 0 && o2 == 0 && o3 == 0 && o4 == 0) {
        const XY ab = b - a;
        const XY cd = d - c;
        const double lab = dot(ab, ab);
        const double lcd = dot(cd, cd);
        const XY axis = lab >= lcd ? ab : cd;
        if (std::fabs(axis.x) >= std::fabs(axis.y)) {
            const double lo = std::max(std::min(a.x, b.x), std::min(c.x, d.x));
            const double hi = std::min(std::max(a.x, b.x), std::max(c.x, d.x));
            if (hi < lo) return SegRelation::none;
            if (hi == lo) return SegRelation::touch;
            return SegRelation::overlap;
        }
        const double lo = std::max(std::min(a.y, b.y), std::min(c.y, d.y));
        const double hi = std::min(std::max(a.y, b.y), std::max(c.y, d.y));
        if (hi < lo) return SegRelation::none;
        if (hi == lo) return SegRelation::touch;
        return SegRelation::overlap;
    }
    if ((o1 > 0) != (o2 > 0) && (o3 > 0) != (o4 > 0) && o1 != 0 &&
        o2 != 0 && o3 != 0 && o4 != 0) {
        return SegRelation::cross;
    }
    if ((o1 == 0 && point_on_segment(c, a, b, 0.0)) ||
        (o2 == 0 && point_on_segment(d, a, b, 0.0)) ||
        (o3 == 0 && point_on_segment(a, c, d, 0.0)) ||
        (o4 == 0 && point_on_segment(b, c, d, 0.0))) {
        return SegRelation::touch;
    }
    return SegRelation::none;
}

} // namespace

const char* status_message(Status status) noexcept {
    switch (status) {
    case Status::ok: return "ok";
    case Status::invalid_argument: return "invalid argument";
    case Status::non_finite_input: return "non-finite input coordinate";
    case Status::self_intersection: return "self-intersecting or touching input";
    case Status::internal_capacity_error: return "internal capacity error";
    case Status::internal_error: return "internal error";
    }
    return "unknown status";
}

class Solver::Impl {
public:
    explicit Impl(const Options& opt) : options_(opt) {}

    Options options_;
    Stats stats_{};

    // Input normalization storage.
    std::vector<XY> pool_a_;
    std::vector<XY> pool_b_;
    std::vector<InputContour> region_a_;
    std::vector<InputContour> region_b_;
    std::vector<ContourView> polygon_views_;
    std::vector<ContourView> api_views_a_;
    std::vector<ContourView> api_views_b_;

    // Convolution and arrangement storage.
    std::vector<Segment> convolution_;
    std::vector<XY> anchor_convex_pts_;
    std::vector<XY> anchor_cone_start_;
    std::vector<XY> anchor_cone_end_;
    std::vector<int> anchor_vertex_sign_;
    std::vector<XY> anchor_degenerate_pts_;
    std::vector<XY> anchor_all_pts_;
    std::vector<ConeEntry> cone_entries_;
    std::vector<std::uint32_t> cone_ranges_;
    std::vector<std::uint32_t> cone_visit_;
    std::uint32_t cone_epoch_ = 0;
    std::vector<Segment> arrangement_input_;
    std::vector<Cut> cuts_;
    std::vector<PointRef> points_;
    std::vector<std::uint32_t> point_vertex_;
    std::vector<XY> vertices_;
    std::vector<ArrSegment> split_segments_;
    std::vector<ArrSegment> arrangement_;

    // Intersection acceleration.
    std::vector<std::uint64_t> grid_entries_;
    std::vector<std::uint32_t> grid_segments_;
    std::vector<std::uint32_t> long_segments_;
    std::vector<Cut> cut_scratch_;
    std::vector<std::uint32_t> edge_owner_;
    std::vector<std::uint32_t> edge_local_;

    // Vertex welding hash.
    std::vector<std::uint64_t> hash_keys_;
    std::vector<std::uint32_t> hash_heads_;
    std::vector<std::uint32_t> hash_next_;
    std::size_t hash_mask_ = 0;

    // Winding sweep.
    std::vector<Event> events_;
    std::vector<std::uint32_t> vertical_order_;
    std::vector<std::uint32_t> treap_left_;
    std::vector<std::uint32_t> treap_right_;
    std::vector<std::uint64_t> treap_priority_;
    std::vector<std::int64_t> treap_sum_;
    std::vector<std::uint32_t> active_nodes_;
    std::uint32_t root_ = 0;
    int64_t wind_left_ = 0;
    int64_t wind_right_ = 0;
    std::vector<int64_t> seg_w_below_;
    std::vector<int64_t> seg_w_above_;
    std::vector<std::uint8_t> seg_has_winding_;
    std::vector<int64_t> vertical_left_;
    std::vector<int64_t> vertical_right_;

    // Boundary chaining and output.
    std::vector<EmitEdge> emitted_;
    std::vector<EmitEdge> canonical_emitted_;
    std::vector<EdgeAngle> halfedges_;
    std::vector<std::uint32_t> out_head_;
    std::vector<std::uint32_t> out_next_;
    std::vector<std::uint8_t> out_angle_indexed_;
    std::vector<std::uint8_t> edge_used_;
    std::vector<std::pair<std::uint64_t, int>> edge_keys_;
    std::vector<XY> out_points_;
    std::vector<XY> out_points_clean_;
    std::vector<OutLoop> out_loops_;
    std::vector<std::uint32_t> loop_order_;
    std::vector<std::uint32_t> loop_parent_;
    std::vector<int> loop_depth_;
    std::vector<int> loop_component_;
    std::vector<XY> loop_sort_points_;
    std::vector<std::uint32_t> normalize_order_;
    std::vector<XY> convex_edges_;

    std::vector<std::uint32_t> fan_edges_;
    std::vector<std::uint32_t> fan_range_;
    std::vector<XY> fan_dirs_;

    Capacity reserved_{};
    std::size_t current_vertices_ = 0;
    std::size_t current_convolution_ = 0;
    std::size_t current_cuts_ = 0;
    std::size_t current_arrangement_ = 0;
    std::size_t current_output_vertices_ = 0;
    std::size_t current_output_loops_ = 0;

    void account(std::vector<Segment>& v, std::size_t n) {
        if (v.capacity() < n) {
            v.reserve(n);
            ++stats_.workspace_expansions;
        }
    }
    void account(std::vector<Cut>& v, std::size_t n) {
        if (v.capacity() < n) {
            v.reserve(n);
            ++stats_.workspace_expansions;
        }
    }
    void account(std::vector<XY>& v, std::size_t n) {
        if (v.capacity() < n) {
            v.reserve(n);
            ++stats_.workspace_expansions;
        }
    }
    void account(std::vector<PointRef>& v, std::size_t n) {
        if (v.capacity() < n) {
            v.reserve(n);
            ++stats_.workspace_expansions;
        }
    }
    void account(std::vector<ArrSegment>& v, std::size_t n) {
        if (v.capacity() < n) {
            v.reserve(n);
            ++stats_.workspace_expansions;
        }
    }

    Status import_region(const RegionView& view, std::vector<XY>& pool,
                         std::vector<InputContour>& contours);
    Status import_polygon(const PolygonView& view, std::vector<XY>& pool,
                          std::vector<InputContour>& contours);
    Status normalize(std::vector<InputContour>& contours, bool check_simple);
    Status check_simple_input(const std::vector<InputContour>& contours);
    void classify_contours(std::vector<InputContour>& contours);
    void remove_collinear(std::vector<InputContour>& contours);

    Status compute_normalized(std::vector<InputContour>& a,
                              std::vector<InputContour>& b, Result& out);
    Status compute_convex(const std::vector<InputContour>& a,
                          const std::vector<InputContour>& b, Result& out);
    Status compute_point(const std::vector<InputContour>& a,
                         const std::vector<InputContour>& b, Result& out,
                         bool a_has_point);
    Status compute_segment_segment(const std::vector<InputContour>& a,
                                   const std::vector<InputContour>& b,
                                   Result& out);
    Status compute_segment_region(const std::vector<InputContour>& a,
                                  const std::vector<InputContour>& b,
                                  Result& out, bool a_is_segment);
    void from_loops(const std::vector<InputContour>& contours, Result& out);

    void build_convolution(const std::vector<InputContour>& a,
                           const std::vector<InputContour>& b);
    void build_cone_index(const std::vector<InputContour>& contours);
    void build_anchor_points(const std::vector<InputContour>& contours);
    void add_edge_vertices(const std::vector<InputContour>& edges,
                           const std::vector<InputContour>& anchors,
                           bool anchors_indexed);
    void add_all_plus(const std::vector<InputContour>& edges);
    void add_segment(XY a, XY b, int multiplicity);

    void dedupe_convolution();
    void split_intersections(double weld);
    void weld_vertices(double weld);
    void build_arrangement();
    void compute_windings(double weld);
    void emit_boundary();
    void chain_output();
    void canonicalize_output();
    void fill_result(Result& out);

    bool point_at_segment_y(std::uint32_t seg, double x, double& y) const;
    std::int64_t winding_at(double x, double y) const;
    std::int64_t prefix_for_node(std::uint32_t node, double x) const;
    bool key_less(std::uint32_t lhs, std::uint32_t rhs, double x) const;
    void treap_insert(std::uint32_t node, double x);
    void treap_erase(std::uint32_t node, double x);
    void treap_pull(std::uint32_t node);
    std::uint32_t treap_insert_rec(std::uint32_t root, std::uint32_t node,
                                   double x);
    std::uint32_t treap_erase_rec(std::uint32_t root, std::uint32_t node,
                                  double x);
    std::uint32_t treap_merge(std::uint32_t a, std::uint32_t b);
    std::pair<std::uint32_t, std::uint32_t> treap_split(std::uint32_t root,
                                                        std::uint32_t key,
                                                        double x);

    void pair_candidates(double weld);
    void process_pair(std::uint32_t i, std::uint32_t j, double weld);
    void add_cut(std::uint32_t seg, double t, XY p);
    void add_endpoint_cut(std::uint32_t seg, XY p);
    XY point_on(std::uint32_t seg, double t) const;

    void translate_region(const std::vector<InputContour>& src,
                          std::vector<InputContour>& dst, double tx, double ty);
    void reset_output();
};

Status Solver::Impl::import_region(const RegionView& view,
                                   std::vector<XY>& pool,
                                   std::vector<InputContour>& contours) {
    contours.clear();
    pool.clear();
    if (view.count != 0 && view.contours == nullptr) {
        return Status::invalid_argument;
    }

    std::size_t total = 0;
    for (std::size_t i = 0; i < view.count; ++i) {
        const ContourView& c = view.contours[i];
        if (c.size != 0 && (c.xs == nullptr || c.ys == nullptr)) {
            return Status::invalid_argument;
        }
        total += c.size;
    }
    if (pool.capacity() < total) {
        pool.reserve(total);
        ++stats_.workspace_expansions;
    }

    for (std::size_t i = 0; i < view.count; ++i) {
        const ContourView& c = view.contours[i];
        if (c.size == 0) {
            continue;
        }
        InputContour out;
        out.count = 0;
        const std::size_t start = pool.size();
        for (std::size_t j = 0; j < c.size; ++j) {
            XY p{c.xs[j], c.ys[j]};
            if (!finite(p)) {
                return Status::non_finite_input;
            }
            if (out.count != 0) {
                XY prev = pool[start + out.count - 1];
                if (lex_equal(prev, p)) {
                    continue;
                }
            }
            pool.push_back(p);
            ++out.count;
        }
        // A repeated closing vertex is accepted and removed.
        if (out.count > 1 && lex_equal(pool[start], pool[start + out.count - 1])) {
            --out.count;
            pool.pop_back();
        }
        if (out.count == 0) {
            continue;
        }
        out.pts = pool.data() + start;
        out.minx = out.maxx = out.pts[0].x;
        out.miny = out.maxy = out.pts[0].y;
        for (std::size_t j = 1; j < out.count; ++j) {
            out.minx = std::min(out.minx, out.pts[j].x);
            out.maxx = std::max(out.maxx, out.pts[j].x);
            out.miny = std::min(out.miny, out.pts[j].y);
            out.maxy = std::max(out.maxy, out.pts[j].y);
        }
        contours.push_back(out);
    }
    return Status::ok;
}

Status Solver::Impl::import_polygon(const PolygonView& view,
                                    std::vector<XY>& pool,
                                    std::vector<InputContour>& contours) {
    polygon_views_.clear();
    polygon_views_.push_back(view.outer);
    for (std::size_t i = 0; i < view.hole_count; ++i) {
        polygon_views_.push_back(view.holes[i]);
    }
    return import_region({polygon_views_.data(), polygon_views_.size()}, pool,
                         contours);
}

Status Solver::Impl::check_simple_input(
    const std::vector<InputContour>& contours) {
    arrangement_input_.clear();
    edge_owner_.clear();
    edge_local_.clear();
    for (std::size_t ci = 0; ci < contours.size(); ++ci) {
        const InputContour& c = contours[ci];
        if (c.kind != 3) {
            continue;
        }
        for (std::size_t ei = 0; ei < c.count; ++ei) {
            Segment s;
            s.a = c.pts[ei];
            s.b = c.pts[(ei + 1) % c.count];
            s.multiplicity = 1;
            if (!lex_equal(s.a, s.b)) {
                s.tag = static_cast<std::uint32_t>(arrangement_input_.size());
                arrangement_input_.push_back(s);
                edge_owner_.push_back(static_cast<std::uint32_t>(ci));
                edge_local_.push_back(static_cast<std::uint32_t>(ei));
            }
        }
    }

    const std::size_t n = arrangement_input_.size();
    if (n < 2) {
        return Status::ok;
    }

    double minx = arrangement_input_[0].a.x;
    double maxx = minx;
    double miny = arrangement_input_[0].a.y;
    double maxy = miny;
    for (const Segment& s : arrangement_input_) {
        minx = std::min(minx, std::min(s.a.x, s.b.x));
        maxx = std::max(maxx, std::max(s.a.x, s.b.x));
        miny = std::min(miny, std::min(s.a.y, s.b.y));
        maxy = std::max(maxy, std::max(s.a.y, s.b.y));
    }
    std::size_t grid_n =
        static_cast<std::size_t>(std::ceil(std::sqrt(static_cast<double>(n))));
    grid_n = std::clamp<std::size_t>(grid_n, 1, 512);
    const double bw = std::max(maxx - minx, 1e-300);
    const double bh = std::max(maxy - miny, 1e-300);
    const double cw = bw / static_cast<double>(grid_n);
    const double ch = bh / static_cast<double>(grid_n);
    const std::size_t base = n + 1;

    grid_entries_.clear();
    long_segments_.clear();
    for (std::size_t i = 0; i < n; ++i) {
        const Segment& s = arrangement_input_[i];
        const double sx0 = std::min(s.a.x, s.b.x);
        const double sx1 = std::max(s.a.x, s.b.x);
        const double sy0 = std::min(s.a.y, s.b.y);
        const double sy1 = std::max(s.a.y, s.b.y);
        std::size_t ix0 = static_cast<std::size_t>((sx0 - minx) / cw);
        std::size_t ix1 = static_cast<std::size_t>((sx1 - minx) / cw);
        std::size_t iy0 = static_cast<std::size_t>((sy0 - miny) / ch);
        std::size_t iy1 = static_cast<std::size_t>((sy1 - miny) / ch);
        ix0 = std::min(ix0, grid_n - 1);
        ix1 = std::min(ix1, grid_n - 1);
        iy0 = std::min(iy0, grid_n - 1);
        iy1 = std::min(iy1, grid_n - 1);
        const std::size_t cells = (ix1 - ix0 + 1) * (iy1 - iy0 + 1);
        if (cells > 4096) {
            long_segments_.push_back(static_cast<std::uint32_t>(i));
            continue;
        }
        for (std::size_t iy = iy0; iy <= iy1; ++iy) {
            for (std::size_t ix = ix0; ix <= ix1; ++ix) {
                const std::uint64_t cell = iy * grid_n + ix;
                grid_entries_.push_back(cell * base + i);
            }
        }
    }
    // The validation grid may need to grow once during warm-up.
    std::sort(grid_entries_.begin(), grid_entries_.end());
    for (std::size_t g = 0; g < grid_entries_.size();) {
        const std::uint64_t cell = grid_entries_[g] / base;
        std::size_t e = g;
        while (e < grid_entries_.size() && grid_entries_[e] / base == cell) {
            ++e;
        }
        for (std::size_t ii = g; ii < e; ++ii) {
            const std::uint32_t i =
                static_cast<std::uint32_t>(grid_entries_[ii] % base);
            for (std::size_t jj = ii + 1; jj < e; ++jj) {
                const std::uint32_t j =
                    static_cast<std::uint32_t>(grid_entries_[jj] % base);
                const SegRelation rel =
                    segment_relation(arrangement_input_[i].a,
                                     arrangement_input_[i].b,
                                     arrangement_input_[j].a,
                                     arrangement_input_[j].b);
                if (rel == SegRelation::none) continue;
                const std::uint32_t oi = edge_owner_[i];
                const std::uint32_t oj = edge_owner_[j];
                if (oi == oj) {
                    const std::size_t ni = contours[oi].count;
                    const std::uint32_t li = edge_local_[i];
                    const std::uint32_t lj = edge_local_[j];
                    const bool adjacent =
                        (li + 1 == lj) || (lj + 1 == li) ||
                        (li == 0 && lj == ni - 1) ||
                        (lj == 0 && li == ni - 1);
                    if (adjacent && rel == SegRelation::touch) {
                        continue;
                    }
                }
                return Status::self_intersection;
            }
        }
        g = e;
    }
    for (std::uint32_t i : long_segments_) {
        for (std::size_t j = 0; j < n; ++j) {
            if (i == j) continue;
            const SegRelation rel =
                segment_relation(arrangement_input_[i].a,
                                 arrangement_input_[i].b,
                                 arrangement_input_[j].a,
                                 arrangement_input_[j].b);
            if (rel == SegRelation::none) continue;
            const std::uint32_t oi = edge_owner_[i];
            const std::uint32_t oj = edge_owner_[j];
            if (oi == oj) {
                const std::size_t ni = contours[oi].count;
                const std::uint32_t li = edge_local_[i];
                const std::uint32_t lj = edge_local_[j];
                const bool adjacent =
                    (li + 1 == lj) || (lj + 1 == li) ||
                    (li == 0 && lj == ni - 1) ||
                    (lj == 0 && li == ni - 1);
                if (adjacent && rel == SegRelation::touch) {
                    continue;
                }
            }
            return Status::self_intersection;
        }
    }
    return Status::ok;
}

void Solver::Impl::add_segment(XY a, XY b, int multiplicity) {
    if (lex_equal(a, b)) {
        return;
    }
    Segment s;
    s.a = a;
    s.b = b;
    s.multiplicity = multiplicity;
    convolution_.push_back(s);
}

void Solver::Impl::build_cone_index(
    const std::vector<InputContour>& contours) {
    anchor_convex_pts_.clear();
    anchor_cone_start_.clear();
    anchor_cone_end_.clear();
    anchor_vertex_sign_.clear();
    anchor_degenerate_pts_.clear();
    anchor_all_pts_.clear();
    cone_entries_.clear();

    for (const InputContour& c : contours) {
        for (std::size_t i = 0; i < c.count; ++i) {
            anchor_all_pts_.push_back(c.pts[i]);
        }
        if (c.kind == 1 || c.kind == 2) {
            for (std::size_t i = 0; i < c.count; ++i) {
                anchor_degenerate_pts_.push_back(c.pts[i]);
            }
            continue;
        }
        if (c.kind != 3) {
            continue;
        }
        for (std::size_t i = 0; i < c.count; ++i) {
            const XY prev = c.pts[(i + c.count - 1) % c.count];
            const XY cur = c.pts[i];
            const XY next = c.pts[(i + 1) % c.count];
            const XY din = cur - prev;
            const XY dout = next - cur;
            const int turn = orient({0.0, 0.0}, din, dout);
            const bool convex =
                c.signed_area > 0.0 ? (turn > 0) : (turn < 0);
            const XY nin{din.y, -din.x};
            const XY nout{dout.y, -dout.x};
            XY start;
            XY end;
            if (c.signed_area > 0.0) {
                start = convex ? nin : nout;
                end = convex ? nout : nin;
            } else {
                start = convex ? nout : nin;
                end = convex ? nin : nout;
            }
            if (convex && cross(start, end) <= 0.0) {
                std::swap(start, end);
            }
            const std::uint32_t id =
                static_cast<std::uint32_t>(anchor_convex_pts_.size());
            anchor_convex_pts_.push_back(cur);
            anchor_cone_start_.push_back(start);
            anchor_cone_end_.push_back(end);
            anchor_vertex_sign_.push_back(convex ? 1 : -1);

            const double sa = std::atan2(start.y, start.x);
            const double ea = std::atan2(end.y, end.x);
            double s0 = sa;
            if (s0 < 0.0) s0 += kTwoPi;
            double delta = ea - sa;
            if (delta < 0.0) delta += kTwoPi;
            const double step = kTwoPi / static_cast<double>(kConeBins);
            const std::uint32_t b0 = static_cast<std::uint32_t>(
                std::floor(s0 / step)) % kConeBins;
            const std::uint32_t nsteps = static_cast<std::uint32_t>(
                std::floor((s0 + delta) / step) - std::floor(s0 / step) + 1.0);
            for (std::uint32_t k = 0; k < nsteps; ++k) {
                cone_entries_.push_back(
                    {id, static_cast<std::uint32_t>((b0 + k) % kConeBins)});
            }
        }
    }

    std::sort(cone_entries_.begin(), cone_entries_.end(),
              [](const ConeEntry& a, const ConeEntry& b) {
                  if (a.bin != b.bin) return a.bin < b.bin;
                  return a.vertex < b.vertex;
              });
    if (cone_ranges_.capacity() < kConeBins + 1) {
        cone_ranges_.reserve(kConeBins + 1);
        ++stats_.workspace_expansions;
    }
    cone_ranges_.assign(kConeBins + 1, 0);
    std::size_t p = 0;
    for (std::uint32_t b = 0; b < kConeBins; ++b) {
        cone_ranges_[b] = static_cast<std::uint32_t>(p);
        while (p < cone_entries_.size() && cone_entries_[p].bin == b) {
            ++p;
        }
    }
    cone_ranges_[kConeBins] = static_cast<std::uint32_t>(p);
    cone_visit_.assign(anchor_convex_pts_.size(), 0);
}

static bool cone_contains(XY start, XY end, XY q) noexcept {
    if (cross(start, end) < 0.0) {
        return orient({0.0, 0.0}, start, q) >= 0 ||
               orient({0.0, 0.0}, q, end) >= 0;
    }
    if (orient({0.0, 0.0}, start, q) < 0) return false;
    if (orient({0.0, 0.0}, q, end) < 0) return false;
    return true;
}

void Solver::Impl::add_edge_vertices(
    const std::vector<InputContour>& edges,
    const std::vector<InputContour>& anchors,
    bool indexes_are_for_anchors) {
    (void)anchors;
    (void)indexes_are_for_anchors;
    constexpr std::uint32_t B = static_cast<std::uint32_t>(kConeBins);
    for (const InputContour& c : edges) {
        if (c.kind == 1) {
            continue;
        }
        const bool force_all = c.kind != 3;
        std::size_t edge_count = c.kind == 2 ? 1 : c.count;
        for (std::size_t ei = 0; ei < edge_count; ++ei) {
            const XY a = c.pts[ei];
            const XY b = c.pts[(ei + 1) % c.count];
            if (lex_equal(a, b)) continue;
            if (force_all) {
                for (XY q : anchor_all_pts_) {
                    add_segment(a + q, b + q, 1);
                }
                continue;
            }

            const XY n{b.y - a.y, -(b.x - a.x)};
            if (++cone_epoch_ == 0) {
                std::fill(cone_visit_.begin(), cone_visit_.end(), 0);
                cone_epoch_ = 1;
            }
            double angle = std::atan2(n.y, n.x);
            if (angle < 0.0) angle += kTwoPi;
            const std::uint32_t bin = static_cast<std::uint32_t>(
                std::floor(angle / (kTwoPi / static_cast<double>(B)))) % B;
            for (int off = -1; off <= 1; ++off) {
                const std::uint32_t bb =
                    static_cast<std::uint32_t>((static_cast<int>(bin) + off +
                                                static_cast<int>(B)) %
                                               static_cast<int>(B));
                for (std::uint32_t k = cone_ranges_[bb];
                     k < cone_ranges_[bb + 1]; ++k) {
                    const std::uint32_t v = cone_entries_[k].vertex;
                    if (cone_visit_[v] == cone_epoch_) continue;
                    if (!cone_contains(anchor_cone_start_[v],
                                       anchor_cone_end_[v], n)) {
                        continue;
                    }
                    cone_visit_[v] = cone_epoch_;
                    const XY q = anchor_convex_pts_[v];
                    add_segment(a + q, b + q, anchor_vertex_sign_[v]);
                }
            }
            for (XY q : anchor_degenerate_pts_) {
                add_segment(a + q, b + q, 1);
            }
        }
    }
}

void Solver::Impl::build_convolution(const std::vector<InputContour>& a,
                                     const std::vector<InputContour>& b) {
    convolution_.clear();
    std::size_t na = 0;
    std::size_t nb = 0;
    for (const InputContour& c : a) na += c.count;
    for (const InputContour& c : b) nb += c.count;
    const std::vector<InputContour>& base = nb < na ? b : a;
    const std::vector<InputContour>& sweep = nb < na ? a : b;
    build_anchor_points(sweep);
    add_all_plus(base);
    build_anchor_points(base);
    add_all_plus(sweep);
    stats_.convolution_segments = convolution_.size();
}

void Solver::Impl::build_anchor_points(
    const std::vector<InputContour>& contours) {
    anchor_all_pts_.clear();
    anchor_degenerate_pts_.clear();
    for (const InputContour& c : contours) {
        for (std::size_t i = 0; i < c.count; ++i) {
            anchor_all_pts_.push_back(c.pts[i]);
        }
        if (c.kind == 1 || c.kind == 2) {
            for (std::size_t i = 0; i < c.count; ++i) {
                anchor_degenerate_pts_.push_back(c.pts[i]);
            }
        }
    }
}

void Solver::Impl::add_all_plus(const std::vector<InputContour>& edges) {
    for (const InputContour& c : edges) {
        if (c.kind == 1) continue;
        const std::size_t edge_count = c.kind == 2 ? 1 : c.count;
        for (std::size_t ei = 0; ei < edge_count; ++ei) {
            const XY a = c.pts[ei];
            const XY b = c.pts[(ei + 1) % c.count];
            if (lex_equal(a, b)) continue;
            for (XY q : anchor_all_pts_) {
                add_segment(a + q, b + q, 1);
            }
        }
    }
}

void Solver::Impl::dedupe_convolution() {
    for (Segment& s : convolution_) {
        if (lex_less(s.b, s.a)) {
            std::swap(s.a, s.b);
            s.multiplicity = -s.multiplicity;
        }
    }
    std::sort(convolution_.begin(), convolution_.end(),
              [](const Segment& a, const Segment& b) {
                  if (a.a.x != b.a.x) return a.a.x < b.a.x;
                  if (a.a.y != b.a.y) return a.a.y < b.a.y;
                  if (a.b.x != b.b.x) return a.b.x < b.b.x;
                  return a.b.y < b.b.y;
              });
    std::size_t write = 0;
    for (std::size_t read = 0; read < convolution_.size();) {
        Segment s = convolution_[read];
        std::size_t j = read + 1;
        while (j < convolution_.size() &&
               lex_equal(convolution_[j].a, s.a) &&
               lex_equal(convolution_[j].b, s.b)) {
            s.multiplicity += convolution_[j].multiplicity;
            ++j;
        }
        if (s.multiplicity < 0) {
            std::swap(s.a, s.b);
            s.multiplicity = -s.multiplicity;
        }
        if (s.multiplicity != 0 && !lex_equal(s.a, s.b)) {
            convolution_[write++] = s;
        }
        read = j;
    }
    convolution_.resize(write);
    stats_.convolution_segments = convolution_.size();
}

XY Solver::Impl::point_on(std::uint32_t seg, double t) const {
    const Segment& s = convolution_[seg];
    if (t <= 0.0) return s.a;
    if (t >= 1.0) return s.b;
    return {s.a.x + (s.b.x - s.a.x) * t, s.a.y + (s.b.y - s.a.y) * t};
}

void Solver::Impl::add_cut(std::uint32_t seg, double t, XY p) {
    if (t < -1e-14) t = 0.0;
    if (t > 1.0 + 1e-14) t = 1.0;
    t = std::clamp(t, 0.0, 1.0);
    cuts_.push_back({seg, t, p});
}

void Solver::Impl::add_endpoint_cut(std::uint32_t seg, XY p) {
    const Segment& s = convolution_[seg];
    const XY d = s.b - s.a;
    const double dd = dot(d, d);
    double t = dd > 0.0 ? dot(p - s.a, d) / dd : 0.0;
    t = std::clamp(t, 0.0, 1.0);
    add_cut(seg, t, p);
}

void Solver::Impl::process_pair(std::uint32_t i, std::uint32_t j,
                                double weld) {
    const Segment& si = convolution_[i];
    const Segment& sj = convolution_[j];
    const SegRelation rel = segment_relation(si.a, si.b, sj.a, sj.b);
    if (rel == SegRelation::none) {
        return;
    }

    if (rel == SegRelation::cross || rel == SegRelation::touch) {
        const XY r = si.b - si.a;
        const XY s = sj.b - sj.a;
        const double den = cross_dd(r, s);
        if (den != 0.0) {
            const double t = cross_dd(sj.a - si.a, s) / den;
            const double u = cross_dd(sj.a - si.a, r) / den;
            const double li = std::hypot(r.x, r.y);
            const double lj = std::hypot(s.x, s.y);
            const double ti = weld / std::max(li, 1e-300);
            const double tj = weld / std::max(lj, 1e-300);
            if (t >= -ti && t <= 1.0 + ti && u >= -tj && u <= 1.0 + tj) {
                const double tc = std::clamp(t, 0.0, 1.0);
                const double uc = std::clamp(u, 0.0, 1.0);
                const XY p = tc == 0.0 ? si.a :
                             (tc == 1.0 ? si.b : point_on(i, tc));
                add_cut(i, tc, p);
                add_cut(j, uc, p);
                ++stats_.intersections;
            }
        }
    }

    if (rel == SegRelation::touch || rel == SegRelation::overlap) {
        if (point_on_segment(sj.a, si.a, si.b, weld)) add_endpoint_cut(i, sj.a);
        if (point_on_segment(sj.b, si.a, si.b, weld)) add_endpoint_cut(i, sj.b);
        if (point_on_segment(si.a, sj.a, sj.b, weld)) add_endpoint_cut(j, si.a);
        if (point_on_segment(si.b, sj.a, sj.b, weld)) add_endpoint_cut(j, si.b);
    }
}

void Solver::Impl::pair_candidates(double weld) {
    const std::size_t n = convolution_.size();
    if (n < 2) {
        return;
    }
    double minx = convolution_[0].a.x;
    double maxx = minx;
    double miny = convolution_[0].a.y;
    double maxy = miny;
    for (const Segment& s : convolution_) {
        minx = std::min(minx, std::min(s.a.x, s.b.x));
        maxx = std::max(maxx, std::max(s.a.x, s.b.x));
        miny = std::min(miny, std::min(s.a.y, s.b.y));
        maxy = std::max(maxy, std::max(s.a.y, s.b.y));
    }
    std::size_t grid_n =
        static_cast<std::size_t>(std::ceil(std::sqrt(static_cast<double>(n))));
    grid_n = std::clamp<std::size_t>(grid_n, 1, 512);
    const double bw = std::max(maxx - minx, 1e-300);
    const double bh = std::max(maxy - miny, 1e-300);
    const double cw = bw / static_cast<double>(grid_n);
    const double ch = bh / static_cast<double>(grid_n);
    const std::size_t base = n + 1;

    grid_entries_.clear();
    long_segments_.clear();
    for (std::size_t i = 0; i < n; ++i) {
        const Segment& s = convolution_[i];
        std::size_t ix0 = static_cast<std::size_t>(
            (std::min(s.a.x, s.b.x) - minx) / cw);
        std::size_t ix1 = static_cast<std::size_t>(
            (std::max(s.a.x, s.b.x) - minx) / cw);
        std::size_t iy0 = static_cast<std::size_t>(
            (std::min(s.a.y, s.b.y) - miny) / ch);
        std::size_t iy1 = static_cast<std::size_t>(
            (std::max(s.a.y, s.b.y) - miny) / ch);
        ix0 = std::min(ix0, grid_n - 1);
        ix1 = std::min(ix1, grid_n - 1);
        iy0 = std::min(iy0, grid_n - 1);
        iy1 = std::min(iy1, grid_n - 1);
        const std::size_t cells = (ix1 - ix0 + 1) * (iy1 - iy0 + 1);
        if (cells > 4096) {
            long_segments_.push_back(static_cast<std::uint32_t>(i));
            continue;
        }
        for (std::size_t iy = iy0; iy <= iy1; ++iy) {
            for (std::size_t ix = ix0; ix <= ix1; ++ix) {
                const std::uint64_t cell = iy * grid_n + ix;
                grid_entries_.push_back(cell * base + i);
            }
        }
    }
    std::sort(grid_entries_.begin(), grid_entries_.end());
    for (std::size_t g = 0; g < grid_entries_.size();) {
        const std::uint64_t cell = grid_entries_[g] / base;
        std::size_t e = g;
        while (e < grid_entries_.size() && grid_entries_[e] / base == cell) {
            ++e;
        }
        for (std::size_t ii = g; ii < e; ++ii) {
            const std::uint32_t i =
                static_cast<std::uint32_t>(grid_entries_[ii] % base);
            for (std::size_t jj = ii + 1; jj < e; ++jj) {
                const std::uint32_t j =
                    static_cast<std::uint32_t>(grid_entries_[jj] % base);
                process_pair(i, j, weld);
            }
        }
        g = e;
    }
    for (std::uint32_t i : long_segments_) {
        for (std::uint32_t j = 0; j < n; ++j) {
            if (i == j) continue;
            process_pair(i, j, weld);
        }
    }
}

void Solver::Impl::split_intersections(double weld) {
    cuts_.clear();
    points_.clear();
    split_segments_.clear();
    stats_.intersections = 0;
    pair_candidates(weld);
    for (std::uint32_t i = 0; i < convolution_.size(); ++i) {
        add_cut(i, 0.0, convolution_[i].a);
        add_cut(i, 1.0, convolution_[i].b);
    }
    std::sort(cuts_.begin(), cuts_.end(), [](const Cut& a, const Cut& b) {
        if (a.segment != b.segment) return a.segment < b.segment;
        return a.t < b.t;
    });

    for (std::size_t g = 0; g < cuts_.size();) {
        const std::uint32_t seg = cuts_[g].segment;
        std::size_t e = g;
        while (e < cuts_.size() && cuts_[e].segment == seg) {
            ++e;
        }
        std::uint32_t first_point = 0;
        XY last{};
        bool has_last = false;
        for (std::size_t k = g; k < e; ++k) {
            XY p = cuts_[k].p;
            const Segment& s = convolution_[seg];
            if (cuts_[k].t <= 0.0) p = s.a;
            if (cuts_[k].t >= 1.0) p = s.b;
            if (has_last) {
                const double dx = p.x - last.x;
                const double dy = p.y - last.y;
                if (dx * dx + dy * dy <= weld * weld) {
                    continue;
                }
            }
            const std::uint32_t pi =
                static_cast<std::uint32_t>(points_.size());
            points_.push_back({p});
            if (!has_last) {
                first_point = pi;
                has_last = true;
            } else {
                ArrSegment sub;
                sub.a = last;
                sub.b = p;
                sub.u = first_point;
                sub.v = pi;
                sub.multiplicity = s.multiplicity;
                split_segments_.push_back(sub);
                first_point = pi;
            }
            last = p;
        }
        g = e;
    }
    stats_.arrangement_segments = split_segments_.size();
}

static std::uint64_t mix64(std::uint64_t x) noexcept {
    x ^= x >> 30;
    x *= 0xbf58476d1ce4e5b9ULL;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebULL;
    x ^= x >> 31;
    return x;
}

static std::uint64_t cell_key(std::int64_t cx, std::int64_t cy) noexcept {
    return mix64(static_cast<std::uint64_t>(cx) * 0x9e3779b97f4a7c15ULL ^
                 (static_cast<std::uint64_t>(cy) + 0x517cc1b727220a95ULL));
}

void Solver::Impl::weld_vertices(double weld) {
    vertices_.clear();
    point_vertex_.resize(points_.size(), 0);
    if (points_.empty()) {
        arrangement_.clear();
        return;
    }

    double max_abs = 1.0;
    for (const PointRef& p : points_) {
        max_abs = std::max(max_abs, std::fabs(p.p.x));
        max_abs = std::max(max_abs, std::fabs(p.p.y));
    }
    const double eps =
        std::max(weld, 4.0 * std::numeric_limits<double>::epsilon() * max_abs);
    const double inv = 1.0 / eps;

    std::size_t slots = 16;
    while (slots < points_.size() * 2) {
        slots <<= 1;
    }
    if (hash_keys_.capacity() < slots) {
        hash_keys_.reserve(slots);
        hash_heads_.reserve(slots);
        ++stats_.workspace_expansions;
    }
    hash_keys_.assign(slots, std::numeric_limits<std::uint64_t>::max());
    hash_heads_.assign(slots, std::numeric_limits<std::uint32_t>::max());
    const std::size_t mask = slots - 1;
    hash_mask_ = mask;
    if (hash_next_.capacity() < points_.size()) {
        hash_next_.reserve(points_.size());
        ++stats_.workspace_expansions;
    }
    hash_next_.resize(points_.size(), std::numeric_limits<std::uint32_t>::max());

    auto cell_coord = [&](double v) -> std::int64_t {
        const double q = std::floor(v * inv);
        if (q <= -4.0e18) return static_cast<std::int64_t>(-4000000000000000000LL);
        if (q >= 4.0e18) return static_cast<std::int64_t>(4000000000000000000LL);
        return static_cast<std::int64_t>(q);
    };
    auto find_slot = [&](std::uint64_t key, bool insert) -> std::size_t {
        if (key == std::numeric_limits<std::uint64_t>::max()) key -= 2;
        std::size_t s = static_cast<std::size_t>(mix64(key)) & mask;
        while (true) {
            const std::uint64_t k = hash_keys_[s];
            if (k == key) return s;
            if (k == std::numeric_limits<std::uint64_t>::max()) {
                if (insert) hash_keys_[s] = key;
                return s;
            }
            s = (s + 1) & mask;
        }
    };

    for (std::size_t i = 0; i < points_.size(); ++i) {
        const XY p = points_[i].p;
        const std::int64_t cx = cell_coord(p.x);
        const std::int64_t cy = cell_coord(p.y);
        std::uint32_t found = std::numeric_limits<std::uint32_t>::max();
        double best = std::numeric_limits<double>::infinity();
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                const std::uint64_t key = cell_key(cx + dx, cy + dy);
                const std::size_t s = find_slot(key, false);
                if (hash_keys_[s] != key) continue;
                for (std::uint32_t v = hash_heads_[s];
                     v != std::numeric_limits<std::uint32_t>::max();
                     v = hash_next_[v]) {
                    const double ddx = vertices_[v].x - p.x;
                    const double ddy = vertices_[v].y - p.y;
                    const double d2 = ddx * ddx + ddy * ddy;
                    if (d2 <= eps * eps && d2 < best) {
                        best = d2;
                        found = v;
                    }
                }
            }
        }
        if (found != std::numeric_limits<std::uint32_t>::max()) {
            point_vertex_[i] = found;
            continue;
        }
        const std::uint32_t vid = static_cast<std::uint32_t>(vertices_.size());
        vertices_.push_back(p);
        point_vertex_[i] = vid;
        const std::size_t s = find_slot(cell_key(cx, cy), true);
        hash_next_[vid] = hash_heads_[s];
        hash_heads_[s] = vid;
    }

    arrangement_.clear();
    for (const ArrSegment& s : split_segments_) {
        ArrSegment a = s;
        a.u = point_vertex_[s.u];
        a.v = point_vertex_[s.v];
        if (a.u == a.v) continue;
        a.a = vertices_[a.u];
        a.b = vertices_[a.v];
        if (lex_less(a.b, a.a)) {
            std::swap(a.u, a.v);
            std::swap(a.a, a.b);
            a.multiplicity = -a.multiplicity;
        }
        arrangement_.push_back(a);
    }
    std::sort(arrangement_.begin(), arrangement_.end(),
              [](const ArrSegment& a, const ArrSegment& b) {
                  if (a.u != b.u) return a.u < b.u;
                  return a.v < b.v;
              });
    std::size_t write = 0;
    for (std::size_t read = 0; read < arrangement_.size();) {
        ArrSegment s = arrangement_[read];
        std::size_t j = read + 1;
        while (j < arrangement_.size() && arrangement_[j].u == s.u &&
               arrangement_[j].v == s.v) {
            s.multiplicity += arrangement_[j].multiplicity;
            ++j;
        }
        if (s.multiplicity < 0) {
            std::swap(s.u, s.v);
            std::swap(s.a, s.b);
            s.multiplicity = -s.multiplicity;
        }
        s.vertical = (s.a.x == s.b.x);
        if (s.multiplicity != 0 && s.u != s.v) {
            arrangement_[write++] = s;
        }
        read = j;
    }
    arrangement_.resize(write);
    stats_.arrangement_segments = arrangement_.size();
}

void Solver::Impl::build_arrangement() {
    // Intersection splitting and welding already produced the final undirected
    // arrangement edges.  This hook is kept for API/implementation symmetry.
}

bool Solver::Impl::point_at_segment_y(std::uint32_t seg, double x,
                                      double& y) const {
    const ArrSegment& s = arrangement_[seg];
    if (s.a.x == s.b.x) {
        y = std::min(s.a.y, s.b.y);
        return true;
    }
    const double t = (x - s.a.x) / (s.b.x - s.a.x);
    y = s.a.y + (s.b.y - s.a.y) * t;
    return true;
}

bool Solver::Impl::key_less(std::uint32_t lhs, std::uint32_t rhs,
                            double x) const {
    const ArrSegment& l = arrangement_[lhs];
    const ArrSegment& r = arrangement_[rhs];
    double ly;
    double ry;
    point_at_segment_y(lhs, x, ly);
    point_at_segment_y(rhs, x, ry);
    if (ly < ry) return true;
    if (ly > ry) return false;
    const double ls = (l.b.y - l.a.y) / (l.b.x - l.a.x);
    const double rs = (r.b.y - r.a.y) / (r.b.x - r.a.x);
    if (ls < rs) return true;
    if (ls > rs) return false;
    return lhs < rhs;
}

void Solver::Impl::treap_pull(std::uint32_t node) {
    const std::uint32_t l = treap_left_[node];
    const std::uint32_t r = treap_right_[node];
    const std::int64_t ls =
        l == std::numeric_limits<std::uint32_t>::max() ? 0 : treap_sum_[l];
    const std::int64_t rs =
        r == std::numeric_limits<std::uint32_t>::max() ? 0 : treap_sum_[r];
    const ArrSegment& s = arrangement_[node];
    const std::int64_t delta =
        s.b.x > s.a.x ? s.multiplicity : -s.multiplicity;
    treap_sum_[node] = ls + rs + delta;
}

std::uint32_t Solver::Impl::treap_merge(std::uint32_t a, std::uint32_t b) {
    const std::uint32_t sent = std::numeric_limits<std::uint32_t>::max();
    if (a == sent) return b;
    if (b == sent) return a;
    if (treap_priority_[a] > treap_priority_[b]) {
        treap_right_[a] = treap_merge(treap_right_[a], b);
        treap_pull(a);
        return a;
    }
    treap_left_[b] = treap_merge(a, treap_left_[b]);
    treap_pull(b);
    return b;
}

std::pair<std::uint32_t, std::uint32_t> Solver::Impl::treap_split(
    std::uint32_t root, std::uint32_t key, double x) {
    const std::uint32_t sent = std::numeric_limits<std::uint32_t>::max();
    if (root == sent) {
        return {sent, sent};
    }
    if (key_less(key, root, x)) {
        auto p = treap_split(treap_left_[root], key, x);
        treap_left_[root] = p.second;
        treap_pull(root);
        return {p.first, root};
    }
    auto p = treap_split(treap_right_[root], key, x);
    treap_right_[root] = p.first;
    treap_pull(root);
    return {root, p.second};
}

std::uint32_t Solver::Impl::treap_insert_rec(std::uint32_t root,
                                             std::uint32_t node, double x) {
    const std::uint32_t sent = std::numeric_limits<std::uint32_t>::max();
    if (root == sent) {
        treap_left_[node] = sent;
        treap_right_[node] = sent;
        treap_pull(node);
        return node;
    }
    if (treap_priority_[node] > treap_priority_[root]) {
        auto p = treap_split(root, node, x);
        treap_left_[node] = p.first;
        treap_right_[node] = p.second;
        treap_pull(node);
        return node;
    }
    if (key_less(node, root, x)) {
        treap_left_[root] = treap_insert_rec(treap_left_[root], node, x);
    } else {
        treap_right_[root] = treap_insert_rec(treap_right_[root], node, x);
    }
    treap_pull(root);
    return root;
}

void Solver::Impl::treap_insert(std::uint32_t node, double x) {
    root_ = treap_insert_rec(root_, node, x);
}

std::uint32_t Solver::Impl::treap_erase_rec(std::uint32_t root,
                                            std::uint32_t node, double x) {
    const std::uint32_t sent = std::numeric_limits<std::uint32_t>::max();
    if (root == sent) return sent;
    if (root == node) {
        return treap_merge(treap_left_[root], treap_right_[root]);
    }
    if (key_less(node, root, x)) {
        treap_left_[root] = treap_erase_rec(treap_left_[root], node, x);
    } else {
        treap_right_[root] = treap_erase_rec(treap_right_[root], node, x);
    }
    treap_pull(root);
    return root;
}

void Solver::Impl::treap_erase(std::uint32_t node, double x) {
    root_ = treap_erase_rec(root_, node, x);
}

std::int64_t Solver::Impl::prefix_for_node(std::uint32_t node,
                                           double x) const {
    const std::uint32_t sent = std::numeric_limits<std::uint32_t>::max();
    std::int64_t ans = 0;
    std::uint32_t cur = root_;
    while (cur != sent) {
        if (cur == node) {
            const std::uint32_t l = treap_left_[cur];
            ans += (l == sent ? 0 : treap_sum_[l]);
            break;
        }
        if (key_less(node, cur, x)) {
            cur = treap_left_[cur];
        } else {
            const std::uint32_t l = treap_left_[cur];
            ans += (l == sent ? 0 : treap_sum_[l]);
            ans += arrangement_[cur].b.x > arrangement_[cur].a.x
                       ? arrangement_[cur].multiplicity
                       : -arrangement_[cur].multiplicity;
            cur = treap_right_[cur];
        }
    }
    return ans;
}

std::int64_t Solver::Impl::winding_at(double x, double y) const {
    const std::uint32_t sent = std::numeric_limits<std::uint32_t>::max();
    std::int64_t ans = 0;
    std::uint32_t cur = root_;
    while (cur != sent) {
        double sy;
        point_at_segment_y(cur, x, sy);
        if (y < sy) {
            cur = treap_left_[cur];
        } else {
            const std::uint32_t l = treap_left_[cur];
            ans += (l == sent ? 0 : treap_sum_[l]);
            ans += arrangement_[cur].b.x > arrangement_[cur].a.x
                       ? arrangement_[cur].multiplicity
                       : -arrangement_[cur].multiplicity;
            cur = treap_right_[cur];
        }
    }
    return ans;
}

void Solver::Impl::compute_windings(double weld) {
    const std::size_t n = arrangement_.size();
    seg_w_below_.resize(n);
    seg_w_above_.resize(n);
    seg_has_winding_.resize(n, 0);
    vertical_left_.resize(n, 0);
    vertical_right_.resize(n, 0);
    if (n == 0) {
        return;
    }

    if (treap_left_.capacity() < n) {
        treap_left_.reserve(n);
        treap_right_.reserve(n);
        treap_sum_.reserve(n);
        treap_priority_.reserve(n);
        ++stats_.workspace_expansions;
    }
    treap_left_.resize(n, std::numeric_limits<std::uint32_t>::max());
    treap_right_.resize(n, std::numeric_limits<std::uint32_t>::max());
    treap_sum_.resize(n, 0);
    treap_priority_.resize(n, 0);
    for (std::size_t i = 0; i < n; ++i) {
        treap_priority_[i] = mix64(static_cast<std::uint64_t>(i) + 0x12345678ULL);
    }

    events_.clear();
    vertical_order_.clear();
    for (std::uint32_t i = 0; i < n; ++i) {
        const ArrSegment& s = arrangement_[i];
        if (s.vertical) {
            vertical_order_.push_back(i);
            continue;
        }
        const double x0 = std::min(s.a.x, s.b.x);
        const double x1 = std::max(s.a.x, s.b.x);
        events_.push_back({x0, i, 1});
        events_.push_back({x1, i, 0});
        events_.push_back({(x0 + x1) * 0.5, i, 2});
    }
    std::sort(events_.begin(), events_.end(), [](const Event& a, const Event& b) {
        if (a.x != b.x) return a.x < b.x;
        if (a.type != b.type) return a.type < b.type;
        return a.segment < b.segment;
    });
    std::sort(vertical_order_.begin(), vertical_order_.end(),
              [&](std::uint32_t a, std::uint32_t b) {
                  return arrangement_[a].a.x < arrangement_[b].a.x;
              });

    const std::uint32_t sent = std::numeric_limits<std::uint32_t>::max();
    root_ = sent;
    for (std::size_t g = 0; g < events_.size();) {
        const double gx = events_[g].x;
        std::size_t e = g;
        while (e < events_.size() && events_[e].x == gx) {
            ++e;
        }

        for (std::size_t k = g; k < e; ++k) {
            if (events_[k].type == 0) {
                treap_erase(events_[k].segment, gx);
            }
        }
        for (std::size_t k = g; k < e; ++k) {
            if (events_[k].type == 1) {
                treap_insert(events_[k].segment, gx);
            }
        }
        for (std::size_t k = g; k < e; ++k) {
            if (events_[k].type == 2) {
                const std::uint32_t seg = events_[k].segment;
                const std::int64_t wb = prefix_for_node(seg, gx);
                seg_w_below_[seg] = wb;
                seg_w_above_[seg] =
                    wb + (arrangement_[seg].b.x > arrangement_[seg].a.x
                              ? arrangement_[seg].multiplicity
                              : -arrangement_[seg].multiplicity);
                seg_has_winding_[seg] = 1;
            }
        }
        for (std::size_t k = g; k < e; ++k) {
            if (events_[k].type == 0) {
                const std::uint32_t seg = events_[k].segment;
                if (!seg_has_winding_[seg]) {
                    const std::int64_t wb = prefix_for_node(seg, gx);
                    seg_w_below_[seg] = wb;
                    seg_w_above_[seg] =
                        wb + (arrangement_[seg].b.x > arrangement_[seg].a.x
                                  ? arrangement_[seg].multiplicity
                                  : -arrangement_[seg].multiplicity);
                    seg_has_winding_[seg] = 1;
                }
            }
        }
        g = e;
    }

    // Vertical edges are evaluated from the left and right active sets at
    // their event x.  Re-sweep those groups once more; the event list is small
    // and this keeps the main sweep allocation-free.
    root_ = sent;
    std::size_t vpos = 0;
    for (std::size_t g = 0; g < events_.size();) {
        const double gx = events_[g].x;
        std::size_t e = g;
        while (e < events_.size() && events_[e].x == gx) {
            ++e;
        }
        while (vpos < vertical_order_.size() &&
               arrangement_[vertical_order_[vpos]].a.x < gx) {
            ++vpos;
        }
        const std::size_t vfirst = vpos;
        while (vpos < vertical_order_.size() &&
               arrangement_[vertical_order_[vpos]].a.x == gx) {
            const std::uint32_t v = vertical_order_[vpos];
            const ArrSegment& s = arrangement_[v];
            const double ym = (s.a.y + s.b.y) * 0.5;
            vertical_left_[v] = winding_at(gx, ym);
            ++vpos;
        }
        for (std::size_t k = g; k < e; ++k) {
            if (events_[k].type == 0) {
                treap_erase(events_[k].segment, gx);
            }
        }
        for (std::size_t k = g; k < e; ++k) {
            if (events_[k].type == 1) {
                treap_insert(events_[k].segment, gx);
            }
        }
        for (std::size_t vi = vfirst; vi < vpos; ++vi) {
            const std::uint32_t v = vertical_order_[vi];
            const ArrSegment& s = arrangement_[v];
            const double ym = (s.a.y + s.b.y) * 0.5;
            vertical_right_[v] = winding_at(gx, ym);
        }
        g = e;
    }
    (void)weld;
}

void Solver::Impl::emit_boundary() {
    emitted_.clear();
    for (std::uint32_t i = 0; i < arrangement_.size(); ++i) {
        const ArrSegment& s = arrangement_[i];
        bool use_original = false;
        bool use_reversed = false;
        if (!s.vertical) {
            if (!seg_has_winding_[i]) continue;
            const std::int64_t wb = seg_w_below_[i];
            const std::int64_t wa = seg_w_above_[i];
            const bool up = s.b.x > s.a.x;
            const std::int64_t left_w = up ? wa : wb;
            const std::int64_t right_w = up ? wb : wa;
            if (left_w > 0 && right_w <= 0) {
                use_original = true;
            } else if (right_w > 0 && left_w <= 0) {
                use_reversed = true;
            }
        } else {
            const std::int64_t left_w = vertical_left_[i];
            const std::int64_t right_w = vertical_right_[i];
            const bool upward = s.b.y > s.a.y;
            if (left_w > 0 && right_w <= 0) {
                use_original = upward;
                use_reversed = !upward;
            } else if (right_w > 0 && left_w <= 0) {
                use_original = !upward;
                use_reversed = upward;
            }
        }
        if (use_original) {
            emitted_.push_back({s.u, s.v});
        } else if (use_reversed) {
            emitted_.push_back({s.v, s.u});
        }
    }
}

void Solver::Impl::chain_output() {
    canonical_emitted_.clear();
    if (emitted_.empty()) {
        out_points_.clear();
        out_loops_.clear();
        return;
    }

    // Collapse duplicate undirected boundary edges and any opposite pair that
    // survived numerical welding.
    canonical_emitted_ = emitted_;
    std::vector<std::pair<std::uint64_t, int>>& keyed = edge_keys_;
    keyed.clear();
    if (keyed.capacity() < canonical_emitted_.size()) {
        keyed.reserve(canonical_emitted_.size());
        ++stats_.workspace_expansions;
    }
    for (const EmitEdge& e : canonical_emitted_) {
        const std::uint32_t lo = std::min(e.u, e.v);
        const std::uint32_t hi = std::max(e.u, e.v);
        keyed.push_back(
            {static_cast<std::uint64_t>(lo) << 32 | static_cast<std::uint64_t>(hi),
             e.u < e.v ? 1 : -1});
    }
    std::sort(keyed.begin(), keyed.end());
    canonical_emitted_.clear();
    for (std::size_t i = 0; i < keyed.size();) {
        const std::uint64_t key = keyed[i].first;
        int sign = 0;
        std::size_t j = i;
        while (j < keyed.size() && keyed[j].first == key) {
            sign += keyed[j].second;
            ++j;
        }
        if (sign != 0) {
            const std::uint32_t lo = static_cast<std::uint32_t>(key >> 32);
            const std::uint32_t hi = static_cast<std::uint32_t>(key & 0xffffffffU);
            if (sign > 0) {
                canonical_emitted_.push_back({lo, hi});
            } else {
                canonical_emitted_.push_back({hi, lo});
            }
        }
        i = j;
    }

    halfedges_.clear();
    for (std::uint32_t i = 0; i < canonical_emitted_.size(); ++i) {
        halfedges_.push_back(
            {canonical_emitted_[i].u, canonical_emitted_[i].v, i});
    }
    std::sort(halfedges_.begin(), halfedges_.end(),
              [&](const EdgeAngle& a, const EdgeAngle& b) {
                  if (a.u != b.u) return a.u < b.u;
                  const XY da = vertices_[a.v] - vertices_[a.u];
                  const XY db = vertices_[b.v] - vertices_[b.u];
                  if (!angle_equal(da, db)) return angle_less(da, db);
                  return a.edge < b.edge;
              });

    if (fan_range_.capacity() < vertices_.size() + 1) {
        fan_range_.reserve(vertices_.size() + 1);
        ++stats_.workspace_expansions;
    }
    fan_range_.assign(vertices_.size() + 1, 0);
    for (const EdgeAngle& h : halfedges_) {
        ++fan_range_[h.u + 1];
    }
    for (std::size_t i = 1; i < fan_range_.size(); ++i) {
        fan_range_[i] += fan_range_[i - 1];
    }

    if (edge_used_.capacity() < canonical_emitted_.size()) {
        edge_used_.reserve(canonical_emitted_.size());
        ++stats_.workspace_expansions;
    }
    edge_used_.assign(canonical_emitted_.size(), 0);
    out_points_.clear();
    out_loops_.clear();

    for (std::uint32_t start = 0; start < canonical_emitted_.size(); ++start) {
        if (edge_used_[start]) continue;
        const std::uint32_t loop_start =
            static_cast<std::uint32_t>(out_points_.size());
        std::uint32_t edge = start;
        bool closed = false;
        for (std::size_t guard = 0; guard <= canonical_emitted_.size(); ++guard) {
            if (edge_used_[edge]) {
                closed = edge == start;
                break;
            }
            edge_used_[edge] = 1;
            const EmitEdge& e = canonical_emitted_[edge];
            out_points_.push_back(vertices_[e.u]);

            const std::uint32_t v = e.v;
            const std::uint32_t lo = fan_range_[v];
            const std::uint32_t hi = fan_range_[v + 1];
            if (lo >= hi) break;
            const XY rev = vertices_[e.u] - vertices_[v];
            std::uint32_t a = lo;
            std::uint32_t b = hi;
            while (a < b) {
                const std::uint32_t mid = (a + b) / 2;
                const EdgeAngle& h = halfedges_[mid];
                const XY d = vertices_[h.v] - vertices_[h.u];
                if (angle_less(d, rev)) {
                    a = mid + 1;
                } else {
                    b = mid;
                }
            }
            const std::uint32_t pred = a == lo ? hi - 1 : a - 1;
            edge = halfedges_[pred].edge;
            if (edge == start) {
                closed = true;
                break;
            }
        }
        const std::uint32_t count =
            static_cast<std::uint32_t>(out_points_.size()) - loop_start;
        if (closed && count >= 3) {
            OutLoop l;
            l.start = loop_start;
            l.count = count;
            out_loops_.push_back(l);
        } else {
            out_points_.resize(loop_start);
        }
    }
}

void Solver::Impl::canonicalize_output() {
    out_points_clean_.clear();
    std::size_t write_loop = 0;
    for (std::size_t li = 0; li < out_loops_.size(); ++li) {
        OutLoop l = out_loops_[li];
        const XY* src = out_points_.data() + l.start;
        const std::uint32_t start =
            static_cast<std::uint32_t>(out_points_clean_.size());
        for (std::uint32_t i = 0; i < l.count; ++i) {
            if (out_points_clean_.size() == start ||
                !lex_equal(out_points_clean_.back(), src[i])) {
                out_points_clean_.push_back(src[i]);
            }
        }
        std::uint32_t count =
            static_cast<std::uint32_t>(out_points_clean_.size()) - start;
        bool changed = true;
        for (int pass = 0; pass < 4 && changed && count >= 3; ++pass) {
            changed = false;
            const std::uint32_t old_start = start;
            std::size_t read_start = out_points_clean_.size() - count;
            std::size_t w = read_start;
            for (std::uint32_t i = 0; i < count; ++i) {
                XY prev =
                    out_points_clean_[read_start + (i + count - 1) % count];
                XY cur = out_points_clean_[read_start + i];
                XY next = out_points_clean_[read_start + (i + 1) % count];
                if (orient(prev, cur, next) == 0 &&
                    dot(cur - prev, next - cur) >= 0.0) {
                    changed = true;
                    continue;
                }
                out_points_clean_[w++] = cur;
            }
            (void)old_start;
            out_points_clean_.resize(w);
            count = static_cast<std::uint32_t>(w) - start;
        }
        if (count < 3) {
            out_points_clean_.resize(start);
            continue;
        }
        l.start = start;
        l.count = count;
        l.area = polygon_area_signed(out_points_clean_.data() + start, count);
        l.perimeter = polygon_perimeter(out_points_clean_.data() + start, count);
        if (std::fabs(l.area) <= 1e-30) {
            out_points_clean_.resize(start);
            continue;
        }
        out_loops_[write_loop++] = l;
    }
    out_loops_.resize(write_loop);
    out_points_.swap(out_points_clean_);
}

void Solver::Impl::fill_result(Result& out) {
    const std::size_t nl = out_loops_.size();
    out.convolution_segments = stats_.convolution_segments;
    out.area = 0.0;
    out.perimeter = 0.0;
    for (Loop& l : out.loops) {
        l.clear();
    }
    for (Component& c : out.components) {
        c.holes.clear();
    }
    if (nl == 0) {
        out.loops.clear();
        out.components.clear();
        stats_.output_loops = 0;
        return;
    }

    loop_order_.clear();
    for (std::uint32_t i = 0; i < nl; ++i) {
        loop_order_.push_back(i);
    }
    std::sort(loop_order_.begin(), loop_order_.end(),
              [&](std::uint32_t a, std::uint32_t b) {
                  const double aa = std::fabs(out_loops_[a].area);
                  const double ab = std::fabs(out_loops_[b].area);
                  if (aa != ab) return aa > ab;
                  return a < b;
              });
    loop_parent_.assign(nl, std::numeric_limits<std::uint32_t>::max());
    loop_depth_.assign(nl, 0);
    loop_component_.assign(nl, -1);

    std::size_t component_count = 0;
    for (std::size_t oi = 0; oi < loop_order_.size(); ++oi) {
        const std::uint32_t li = loop_order_[oi];
        OutLoop& l = out_loops_[li];
        const XY rep = out_points_[l.start];
        double best = 0.0;
        std::uint32_t parent = std::numeric_limits<std::uint32_t>::max();
        for (std::size_t oj = 0; oj < oi; ++oj) {
            const std::uint32_t pj = loop_order_[oj];
            const OutLoop& p = out_loops_[pj];
            if (std::fabs(p.area) <= std::fabs(l.area)) continue;
            if (point_in_loop(rep, out_points_.data() + p.start, p.count)) {
                const double area = std::fabs(p.area);
                if (parent == std::numeric_limits<std::uint32_t>::max() ||
                    area < best) {
                    parent = pj;
                    best = area;
                }
            }
        }
        loop_parent_[li] = parent;
        const int depth =
            parent == std::numeric_limits<std::uint32_t>::max()
                ? 0
                : loop_depth_[parent] + 1;
        loop_depth_[li] = depth;
        const bool want_hole = (depth & 1) != 0;
        if ((l.area < 0.0) != want_hole) {
            std::reverse(out_points_.begin() + l.start,
                         out_points_.begin() + l.start + l.count);
            l.area = -l.area;
        }
        l.depth = depth;
        l.hole = want_hole;
        l.parent = parent == std::numeric_limits<std::uint32_t>::max()
                       ? -1
                       : static_cast<int>(parent);
        if (!want_hole) {
            l.component = static_cast<int>(component_count++);
        } else {
            l.component = loop_component_[parent];
        }
        loop_component_[li] = l.component;
    }

    if (out.loops.size() != nl) {
        out.loops.resize(nl);
    }
    if (out.components.size() != component_count) {
        out.components.resize(component_count);
    }

    double area_sum = 0.0;
    double area_comp = 0.0;
    double perimeter = 0.0;
    for (std::size_t i = 0; i < nl; ++i) {
        const OutLoop& l = out_loops_[i];
        Loop& dst = out.loops[i];
        dst.hole = l.hole;
        dst.depth = static_cast<std::size_t>(l.depth);
        dst.parent = l.parent < 0
                         ? Loop::kNoParent
                         : static_cast<std::size_t>(l.parent);
        dst.component = static_cast<std::size_t>(l.component);
        if (dst.xs.size() < l.count) dst.xs.resize(l.count);
        if (dst.ys.size() < l.count) dst.ys.resize(l.count);
        for (std::uint32_t k = 0; k < l.count; ++k) {
            dst.xs[k] = out_points_[l.start + k].x;
            dst.ys[k] = out_points_[l.start + k].y;
        }
        dst.xs.resize(l.count);
        dst.ys.resize(l.count);

        const double y = l.area - area_comp;
        const double t = area_sum + y;
        area_comp = (t - area_sum) - y;
        area_sum = t;
        perimeter += l.perimeter;
        if (!l.hole) {
            out.components[l.component].outer = i;
        } else {
            out.components[l.component].holes.push_back(i);
        }
    }
    out.loops.resize(nl);
    out.area = area_sum;
    out.perimeter = perimeter;
    stats_.output_loops = nl;
}

void Solver::Impl::from_loops(const std::vector<InputContour>& contours,
                              Result& out) {
    out_points_.clear();
    out_loops_.clear();
    for (const InputContour& c : contours) {
        if (c.kind != 3) continue;
        OutLoop l;
        l.start = static_cast<std::uint32_t>(out_points_.size());
        l.count = static_cast<std::uint32_t>(c.count);
        for (std::size_t i = 0; i < c.count; ++i) {
            out_points_.push_back(c.pts[i]);
        }
        l.area = c.signed_area;
        l.perimeter = polygon_perimeter(c.pts, c.count);
        out_loops_.push_back(l);
    }
    canonicalize_output();
    fill_result(out);
}

Status Solver::Impl::compute_point(const std::vector<InputContour>& a,
                                   const std::vector<InputContour>& b,
                                   Result& out, bool a_has_point) {
    const std::vector<InputContour>& moving = a_has_point ? b : a;
    const std::vector<InputContour>& points = a_has_point ? a : b;
    XY offset{0.0, 0.0};
    for (const InputContour& c : points) {
        if (c.kind == 1) {
            offset = c.pts[0];
            break;
        }
    }
    // A translated region has the same winding and nesting; translating the
    // stored normalized coordinates in place is allocation-free.
    for (const InputContour& c : moving) {
        for (std::size_t i = 0; i < c.count; ++i) {
            c.pts[i].x += offset.x;
            c.pts[i].y += offset.y;
        }
    }
    from_loops(moving, out);
    return Status::ok;
}

Status Solver::Impl::compute_segment_segment(
    const std::vector<InputContour>& a, const std::vector<InputContour>& b,
    Result& out) {
    const InputContour* sa = nullptr;
    const InputContour* sb = nullptr;
    for (const InputContour& c : a) {
        if (c.kind == 2) {
            sa = &c;
            break;
        }
    }
    for (const InputContour& c : b) {
        if (c.kind == 2) {
            sb = &c;
            break;
        }
    }
    out_points_.clear();
    out_loops_.clear();
    if (sa == nullptr || sb == nullptr) {
        fill_result(out);
        return Status::ok;
    }
    XY p[4];
    p[0] = sa->pts[0] + sb->pts[0];
    p[1] = sa->pts[0] + sb->pts[1];
    p[2] = sa->pts[1] + sb->pts[0];
    p[3] = sa->pts[1] + sb->pts[1];
    std::array<XY, 4> q{p[0], p[1], p[2], p[3]};
    std::sort(q.begin(), q.end(), lex_less);
    XY hull[8];
    std::size_t k = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        if (i != 0 && lex_equal(q[i], q[i - 1])) continue;
        while (k >= 2 && orient(hull[k - 2], hull[k - 1], q[i]) <= 0) {
            --k;
        }
        hull[k++] = q[i];
    }
    const std::size_t lower = k;
    for (std::size_t i = 4; i-- > 0;) {
        if (i != 3 && lex_equal(q[i], q[i + 1])) continue;
        while (k > lower && orient(hull[k - 2], hull[k - 1], q[i]) <= 0) {
            --k;
        }
        hull[k++] = q[i];
    }
    if (k > 1) --k;
    if (k >= 3) {
        const double area = polygon_area_signed(hull, k);
        if (std::fabs(area) > 1e-30) {
            OutLoop l;
            l.start = 0;
            l.count = static_cast<std::uint32_t>(k);
            l.area = area;
            l.perimeter = polygon_perimeter(hull, k);
            for (std::size_t i = 0; i < k; ++i) out_points_.push_back(hull[i]);
            out_loops_.push_back(l);
        }
    }
    canonicalize_output();
    fill_result(out);
    return Status::ok;
}

Status Solver::Impl::compute_segment_region(
    const std::vector<InputContour>& a, const std::vector<InputContour>& b,
    Result& out, bool a_is_segment) {
    const std::vector<InputContour>& seg_region = a_is_segment ? a : b;
    const std::vector<InputContour>& other = a_is_segment ? b : a;
    const InputContour* seg = nullptr;
    for (const InputContour& c : seg_region) {
        if (c.kind == 2) {
            seg = &c;
            break;
        }
    }
    if (seg == nullptr) {
        out_points_.clear();
        out_loops_.clear();
        fill_result(out);
        return Status::ok;
    }
    const XY a0 = seg->pts[0];
    const XY a1 = seg->pts[1];
    const XY v = a1 - a0;
    const XY nseg{v.y, -v.x};
    const XY nseg_rev{-v.y, v.x};
    if (lex_equal(a0, a1)) {
        return compute_point(seg_region, other, out, true);
    }

    build_cone_index(other);
    convolution_.clear();
    bool has_up = false;
    bool has_down = false;
    for (const InputContour& c : other) {
        if (c.kind != 3) continue;
        for (std::size_t i = 0; i < c.count; ++i) {
            const XY e0 = c.pts[i];
            const XY e1 = c.pts[(i + 1) % c.count];
            const XY d = e1 - e0;
            const XY n{d.y, -d.x};
            const double t = dot(n, v);
            if (t <= 0.0) add_segment(e0 + a0, e1 + a0, 1);
            if (t >= 0.0) add_segment(e0 + a1, e1 + a1, 1);
            if (angle_equal(n, nseg)) has_up = true;
            if (angle_equal(n, nseg_rev)) has_down = true;
        }
    }
    if (!has_up) {
        for (std::size_t i = 0; i < anchor_convex_pts_.size(); ++i) {
            if (!cone_contains(anchor_cone_start_[i], anchor_cone_end_[i],
                               nseg)) {
                continue;
            }
            const XY q = anchor_convex_pts_[i];
            add_segment(a0 + q, a1 + q, 1);
        }
    }
    if (!has_down) {
        for (std::size_t i = 0; i < anchor_convex_pts_.size(); ++i) {
            if (!cone_contains(anchor_cone_start_[i], anchor_cone_end_[i],
                               nseg_rev)) {
                continue;
            }
            const XY q = anchor_convex_pts_[i];
            add_segment(a1 + q, a0 + q, 1);
        }
    }
    dedupe_convolution();
    if (convolution_.empty()) {
        out_points_.clear();
        out_loops_.clear();
        fill_result(out);
        return Status::ok;
    }

    double max_abs = 1.0;
    for (const Segment& s : convolution_) {
        max_abs = std::max(max_abs, std::fabs(s.a.x));
        max_abs = std::max(max_abs, std::fabs(s.a.y));
        max_abs = std::max(max_abs, std::fabs(s.b.x));
        max_abs = std::max(max_abs, std::fabs(s.b.y));
    }
    const double relative =
        options_.weld_relative_epsilon > 0.0
            ? options_.weld_relative_epsilon
            : 4.0 * std::numeric_limits<double>::epsilon();
    const double weld = std::max(relative * max_abs, 1e-300);
    split_intersections(weld);
    weld_vertices(weld);
    compute_windings(weld);
    emit_boundary();
    chain_output();
    canonicalize_output();
    fill_result(out);
    return Status::ok;
}

Status Solver::Impl::compute_convex(const std::vector<InputContour>& a,
                                    const std::vector<InputContour>& b,
                                    Result& out) {
    const InputContour& ca = a[0];
    const InputContour& cb = b[0];
    auto lowest = [](const InputContour& c) -> XY {
        XY p = c.pts[0];
        for (std::size_t i = 1; i < c.count; ++i) {
            if (c.pts[i].y < p.y ||
                (c.pts[i].y == p.y && c.pts[i].x < p.x)) {
                p = c.pts[i];
            }
        }
        return p;
    };
    const XY start = lowest(ca) + lowest(cb);
    convex_edges_.clear();
    for (const InputContour* c : {&ca, &cb}) {
        for (std::size_t i = 0; i < c->count; ++i) {
            convex_edges_.push_back(
                c->pts[(i + 1) % c->count] - c->pts[i]);
        }
    }
    std::sort(convex_edges_.begin(), convex_edges_.end(), angle_less);
    out_points_.clear();
    out_loops_.clear();
    out_points_.push_back(start);
    XY p = start;
    std::size_t groups = 0;
    for (std::size_t i = 0; i < convex_edges_.size();) {
        XY d = convex_edges_[i];
        std::size_t j = i + 1;
        while (j < convex_edges_.size() &&
               angle_equal(convex_edges_[j], d)) {
            d = d + convex_edges_[j];
            ++j;
        }
        ++groups;
        // Number of groups is known only after the loop; append until closure
        // by testing whether the accumulated point equals the start.
        p = p + d;
        if (!lex_equal(p, start) && j < convex_edges_.size()) {
            out_points_.push_back(p);
        }
        i = j;
    }
    if (out_points_.size() < 3) {
        out_points_.clear();
        fill_result(out);
        return Status::ok;
    }
    OutLoop l;
    l.start = 0;
    l.count = static_cast<std::uint32_t>(out_points_.size());
    l.area = polygon_area_signed(out_points_.data(), l.count);
    l.perimeter = polygon_perimeter(out_points_.data(), l.count);
    out_loops_.push_back(l);
    canonicalize_output();
    fill_result(out);
    (void)groups;
    return Status::ok;
}

Status Solver::Impl::compute_normalized(std::vector<InputContour>& a,
                                        std::vector<InputContour>& b,
                                        Result& out) {
    if (a.empty() || b.empty()) {
        out_points_.clear();
        out_loops_.clear();
        fill_result(out);
        return Status::ok;
    }

    const bool a_single_point = a.size() == 1 && a[0].kind == 1;
    const bool b_single_point = b.size() == 1 && b[0].kind == 1;
    if (a_single_point || b_single_point) {
        return compute_point(a, b, out, a_single_point);
    }
    const bool a_single_segment = a.size() == 1 && a[0].kind == 2;
    const bool b_single_segment = b.size() == 1 && b[0].kind == 2;
    if (a_single_segment && b_single_segment) {
        return compute_segment_segment(a, b, out);
    }
    if (a_single_segment || b_single_segment) {
        return compute_segment_region(a, b, out, a_single_segment);
    }

    if (a.size() == 1 && b.size() == 1 && a[0].kind == 3 &&
        b[0].kind == 3) {
        bool a_convex = true;
        bool b_convex = true;
        for (std::size_t i = 0; i < a[0].count; ++i) {
            if (orient(a[0].pts[(i + a[0].count - 1) % a[0].count],
                       a[0].pts[i], a[0].pts[(i + 1) % a[0].count]) <= 0) {
                a_convex = false;
                break;
            }
        }
        for (std::size_t i = 0; i < b[0].count; ++i) {
            if (orient(b[0].pts[(i + b[0].count - 1) % b[0].count],
                       b[0].pts[i], b[0].pts[(i + 1) % b[0].count]) <= 0) {
                b_convex = false;
                break;
            }
        }
        if (a_convex && b_convex) {
            return compute_convex(a, b, out);
        }
    }

    build_convolution(a, b);
    dedupe_convolution();
    if (convolution_.empty()) {
        out_points_.clear();
        out_loops_.clear();
        fill_result(out);
        return Status::ok;
    }
    double max_abs = 1.0;
    for (const Segment& s : convolution_) {
        max_abs = std::max(max_abs, std::fabs(s.a.x));
        max_abs = std::max(max_abs, std::fabs(s.a.y));
        max_abs = std::max(max_abs, std::fabs(s.b.x));
        max_abs = std::max(max_abs, std::fabs(s.b.y));
    }
    const double relative =
        options_.weld_relative_epsilon > 0.0
            ? options_.weld_relative_epsilon
            : 4.0 * std::numeric_limits<double>::epsilon();
    const double weld = std::max(relative * max_abs, 1e-300);

    split_intersections(weld);
    weld_vertices(weld);
    build_arrangement();
    compute_windings(weld);
    emit_boundary();
    chain_output();
    canonicalize_output();
    fill_result(out);
    return Status::ok;
}

void Solver::Impl::remove_collinear(std::vector<InputContour>& contours) {
    for (InputContour& c : contours) {
        if (c.count < 3) {
            c.signed_area = 0.0;
            c.abs_area = 0.0;
            c.kind = c.count == 1 ? 1 : (c.count == 2 ? 2 : 0);
            continue;
        }

        // If every vertex is collinear, reduce the contour to its extreme
        // segment endpoints.
        bool all_collinear = true;
        const XY base = c.pts[0];
        const XY dir = c.pts[1] - base;
        for (std::size_t i = 2; i < c.count; ++i) {
            if (orient(base, c.pts[1], c.pts[i]) != 0) {
                all_collinear = false;
                break;
            }
        }
        if (all_collinear) {
            XY lo = c.pts[0];
            XY hi = c.pts[0];
            for (std::size_t i = 1; i < c.count; ++i) {
                if (lex_less(c.pts[i], lo)) lo = c.pts[i];
                if (lex_less(hi, c.pts[i])) hi = c.pts[i];
            }
            c.pts[0] = lo;
            c.pts[1] = hi;
            c.count = lex_equal(lo, hi) ? 1 : 2;
            c.kind = c.count == 1 ? 1 : 2;
            c.signed_area = 0.0;
            c.abs_area = 0.0;
            (void)dir;
            continue;
        }

        // Remove exact collinear interior vertices.  A repeated pass handles
        // runs where removal exposes another collinear vertex.
        for (int pass = 0; pass < 2; ++pass) {
            if (c.count < 3) break;
            std::size_t write = 0;
            for (std::size_t i = 0; i < c.count; ++i) {
                XY prev = c.pts[(i + c.count - 1) % c.count];
                XY cur = c.pts[i];
                XY next = c.pts[(i + 1) % c.count];
                if (orient(prev, cur, next) == 0 &&
                    dot(cur - prev, next - cur) >= 0.0) {
                    continue;
                }
                c.pts[write++] = cur;
            }
            if (write == c.count) break;
            c.count = write;
        }
        if (c.count < 3) {
            c.kind = c.count == 1 ? 1 : 2;
            c.signed_area = 0.0;
            c.abs_area = 0.0;
            continue;
        }

        c.signed_area = polygon_area_signed(c.pts, c.count);
        double max_coord = 1.0;
        for (std::size_t i = 0; i < c.count; ++i) {
            max_coord = std::max(max_coord, std::fabs(c.pts[i].x));
            max_coord = std::max(max_coord, std::fabs(c.pts[i].y));
        }
        const double area_eps =
            max_coord * max_coord * 32.0 * std::numeric_limits<double>::epsilon();
        if (std::fabs(c.signed_area) <= area_eps) {
            // Numerically zero-area closed loop: retain its full extent as an
            // open segment rather than inventing a filled sliver.
            XY lo = c.pts[0];
            XY hi = c.pts[0];
            for (std::size_t i = 1; i < c.count; ++i) {
                if (lex_less(c.pts[i], lo)) lo = c.pts[i];
                if (lex_less(hi, c.pts[i])) hi = c.pts[i];
            }
            c.pts[0] = lo;
            c.pts[1] = hi;
            c.count = lex_equal(lo, hi) ? 1 : 2;
            c.kind = c.count == 1 ? 1 : 2;
            c.signed_area = 0.0;
            c.abs_area = 0.0;
            continue;
        }

        c.kind = 3;
        c.abs_area = std::fabs(c.signed_area);
        c.minx = c.maxx = c.pts[0].x;
        c.miny = c.maxy = c.pts[0].y;
        for (std::size_t i = 1; i < c.count; ++i) {
            c.minx = std::min(c.minx, c.pts[i].x);
            c.maxx = std::max(c.maxx, c.pts[i].x);
            c.miny = std::min(c.miny, c.pts[i].y);
            c.maxy = std::max(c.maxy, c.pts[i].y);
        }
    }
}

Status Solver::Impl::normalize(std::vector<InputContour>& contours,
                               bool check_simple) {
    remove_collinear(contours);

    // Determine geometric containment, then assign nesting depth and the
    // canonical material-on-the-left winding.
    std::size_t n = contours.size();
    std::vector<std::uint32_t>& order = normalize_order_;
    order.clear();
    if (order.capacity() < n) {
        order.reserve(n);
        ++stats_.workspace_expansions;
    }
    for (std::size_t i = 0; i < n; ++i) {
        contours[i].parent = -1;
        contours[i].depth = 0;
        if (contours[i].kind == 3) {
            order.push_back(static_cast<std::uint32_t>(i));
        }
    }
    std::sort(order.begin(), order.end(), [&](std::uint32_t i, std::uint32_t j) {
        if (contours[i].abs_area != contours[j].abs_area) {
            return contours[i].abs_area > contours[j].abs_area;
        }
        return i < j;
    });

    for (std::size_t oi = 0; oi < order.size(); ++oi) {
        InputContour& c = contours[order[oi]];
        const XY rep = c.pts[0];
        double best_area = 0.0;
        int parent = -1;
        for (std::size_t oj = 0; oj < oi; ++oj) {
            InputContour& p = contours[order[oj]];
            if (p.kind != 3 || p.abs_area <= c.abs_area) continue;
            if (rep.x < p.minx || rep.x > p.maxx || rep.y < p.miny ||
                rep.y > p.maxy) {
                continue;
            }
            if (!point_in_loop(rep, p.pts, p.count)) continue;
            if (parent < 0 || p.abs_area < best_area) {
                parent = static_cast<int>(order[oj]);
                best_area = p.abs_area;
            }
        }
        c.parent = parent;
        c.depth = parent < 0 ? 0 : contours[parent].depth + 1;

        const bool want_ccw = (c.depth % 2) == 0;
        if ((c.signed_area > 0.0) != want_ccw) {
            std::reverse(c.pts, c.pts + c.count);
            c.signed_area = -c.signed_area;
        }
    }

    if (check_simple) {
        return check_simple_input(contours);
    }
    return Status::ok;
}

Solver::Solver() : impl_(new Impl(Options{})) {}

Solver::Solver(const Options& options) : impl_(new Impl(options)) {}

Solver::~Solver() { delete impl_; }

Solver::Solver(Solver&& other) noexcept : impl_(other.impl_) {
    other.impl_ = nullptr;
}

Solver& Solver::operator=(Solver&& other) noexcept {
    if (this != &other) {
        delete impl_;
        impl_ = other.impl_;
        other.impl_ = nullptr;
    }
    return *this;
}

Status Solver::compute(const Region& a, const Region& b, Result& out) {
    if (!impl_) return Status::internal_error;
    auto& api_views_a_ = impl_->api_views_a_;
    auto& api_views_b_ = impl_->api_views_b_;
    api_views_a_.clear();
    api_views_b_.clear();
    if (api_views_a_.capacity() < a.contours.size()) {
        api_views_a_.reserve(a.contours.size());
    }
    if (api_views_b_.capacity() < b.contours.size()) {
        api_views_b_.reserve(b.contours.size());
    }
    for (const Contour& c : a.contours) {
        api_views_a_.push_back({c.xs.data(), c.ys.data(), c.xs.size()});
    }
    for (const Contour& c : b.contours) {
        api_views_b_.push_back({c.xs.data(), c.ys.data(), c.xs.size()});
    }
    return compute(RegionView{api_views_a_.data(), api_views_a_.size()},
                   RegionView{api_views_b_.data(), api_views_b_.size()}, out);
}

Status Solver::compute(const Polygon& a, const Polygon& b, Result& out) {
    if (!impl_) return Status::internal_error;
    auto& api_views_a_ = impl_->api_views_a_;
    auto& api_views_b_ = impl_->api_views_b_;
    api_views_a_.clear();
    api_views_b_.clear();
    if (api_views_a_.capacity() < a.holes.size()) {
        api_views_a_.reserve(a.holes.size());
    }
    if (api_views_b_.capacity() < b.holes.size()) {
        api_views_b_.reserve(b.holes.size());
    }
    for (const Contour& c : a.holes) {
        api_views_a_.push_back({c.xs.data(), c.ys.data(), c.xs.size()});
    }
    for (const Contour& c : b.holes) {
        api_views_b_.push_back({c.xs.data(), c.ys.data(), c.xs.size()});
    }
    PolygonView pa{{a.outer_x.data(), a.outer_y.data(), a.outer_x.size()},
                   api_views_a_.data(), api_views_a_.size()};
    PolygonView pb{{b.outer_x.data(), b.outer_y.data(), b.outer_x.size()},
                   api_views_b_.data(), api_views_b_.size()};
    return compute(pa, pb, out);
}

Status Solver::compute(const Region& a, const Polygon& b, Result& out) {
    if (!impl_) return Status::internal_error;
    auto& va = impl_->api_views_a_;
    auto& vb = impl_->api_views_b_;
    va.clear();
    vb.clear();
    if (va.capacity() < a.contours.size()) {
        va.reserve(a.contours.size());
    }
    if (vb.capacity() < b.holes.size() + 1) {
        vb.reserve(b.holes.size() + 1);
    }
    for (const Contour& c : a.contours) {
        va.push_back({c.xs.data(), c.ys.data(), c.xs.size()});
    }
    vb.push_back({b.outer_x.data(), b.outer_y.data(), b.outer_x.size()});
    for (const Contour& c : b.holes) {
        vb.push_back({c.xs.data(), c.ys.data(), c.xs.size()});
    }
    return compute(RegionView{va.data(), va.size()},
                   RegionView{vb.data(), vb.size()}, out);
}

Status Solver::compute(const Polygon& a, const Region& b, Result& out) {
    if (!impl_) return Status::internal_error;
    auto& va = impl_->api_views_a_;
    auto& vb = impl_->api_views_b_;
    va.clear();
    vb.clear();
    if (va.capacity() < a.holes.size() + 1) {
        va.reserve(a.holes.size() + 1);
    }
    if (vb.capacity() < b.contours.size()) {
        vb.reserve(b.contours.size());
    }
    va.push_back({a.outer_x.data(), a.outer_y.data(), a.outer_x.size()});
    for (const Contour& c : a.holes) {
        va.push_back({c.xs.data(), c.ys.data(), c.xs.size()});
    }
    for (const Contour& c : b.contours) {
        vb.push_back({c.xs.data(), c.ys.data(), c.xs.size()});
    }
    return compute(RegionView{va.data(), va.size()},
                   RegionView{vb.data(), vb.size()}, out);
}

Status Solver::compute(const RegionView& a, const RegionView& b, Result& out) {
    if (!impl_) return Status::internal_error;
    impl_->stats_.convolution_segments = 0;
    impl_->stats_.arrangement_segments = 0;
    impl_->stats_.intersections = 0;
    impl_->stats_.output_loops = 0;

    Status st = impl_->import_region(a, impl_->pool_a_, impl_->region_a_);
    if (st != Status::ok) return st;
    st = impl_->import_region(b, impl_->pool_b_, impl_->region_b_);
    if (st != Status::ok) return st;
    st = impl_->normalize(impl_->region_a_, impl_->options_.validate_input);
    if (st != Status::ok) return st;
    st = impl_->normalize(impl_->region_b_, impl_->options_.validate_input);
    if (st != Status::ok) return st;
    return impl_->compute_normalized(impl_->region_a_, impl_->region_b_, out);
}

Status Solver::compute(const PolygonView& a, const PolygonView& b,
                       Result& out) {
    if (!impl_) return Status::internal_error;
    impl_->stats_.convolution_segments = 0;
    impl_->stats_.arrangement_segments = 0;
    impl_->stats_.intersections = 0;
    impl_->stats_.output_loops = 0;

    Status st = impl_->import_polygon(a, impl_->pool_a_, impl_->region_a_);
    if (st != Status::ok) return st;
    st = impl_->import_polygon(b, impl_->pool_b_, impl_->region_b_);
    if (st != Status::ok) return st;
    st = impl_->normalize(impl_->region_a_, impl_->options_.validate_input);
    if (st != Status::ok) return st;
    st = impl_->normalize(impl_->region_b_, impl_->options_.validate_input);
    if (st != Status::ok) return st;
    return impl_->compute_normalized(impl_->region_a_, impl_->region_b_, out);
}

void Solver::reserve(const Capacity& capacity) {
    if (!impl_) return;
    auto grow = [&](auto& vec, std::size_t n) {
        if (vec.capacity() < n) {
            vec.reserve(n);
            ++impl_->stats_.workspace_expansions;
        }
    };
    grow(impl_->pool_a_, capacity.input_vertices);
    grow(impl_->pool_b_, capacity.input_vertices);
    grow(impl_->convolution_, capacity.convolution_segments);
    grow(impl_->cuts_, capacity.intersection_points);
    grow(impl_->points_, capacity.intersection_points);
    grow(impl_->split_segments_, capacity.arrangement_segments);
    grow(impl_->arrangement_, capacity.arrangement_segments);
    grow(impl_->vertices_, capacity.output_vertices);
    grow(impl_->out_points_, capacity.output_vertices);
    grow(impl_->out_points_clean_, capacity.output_vertices);
    grow(impl_->out_loops_, capacity.output_loops);
}

void Solver::reset_workspace() noexcept {
    if (!impl_) return;
    impl_->pool_a_.clear();
    impl_->pool_b_.clear();
    impl_->region_a_.clear();
    impl_->region_b_.clear();
    impl_->convolution_.clear();
    impl_->cuts_.clear();
    impl_->points_.clear();
    impl_->split_segments_.clear();
    impl_->arrangement_.clear();
    impl_->vertices_.clear();
    impl_->out_points_.clear();
    impl_->out_points_clean_.clear();
    impl_->out_loops_.clear();
}

const Stats& Solver::stats() const noexcept { return impl_->stats_; }

const Options& Solver::options() const noexcept { return impl_->options_; }

void Solver::set_options(const Options& options) noexcept {
    if (impl_) impl_->options_ = options;
}

} // namespace msum

