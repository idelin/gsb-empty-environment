#pragma once

#include "region.h"
#include "spatial_hash.h"

namespace cnested::detail {

// One fully transformed part instance in the coil.
struct PlacedPart {
    const Part* part = nullptr;
    std::vector<Loop> loops;  // [outer, holes...] in world coordinates
    std::vector<Curve> flat_curves;  // all curves flattened for pair tests
    std::vector<BBox> curve_boxes;  // parallel flattened bbox per curve
    BBox box;
    Vec2 material_point;
    real rotation = 0;
    Vec2 pos{0, 0};
};

inline BBox loops_bbox(const std::vector<Loop>& loops) noexcept {
    BBox b;
    for (const Loop& l : loops)
        for (const Curve& c : l.curves) {
            BBox cb = curve_bbox(c);
            if (!b.valid) b = cb;
            else b.add(cb);
        }
    return b;
}

inline PlacedPart make_placed(const Part& part, real angle, Vec2 pos) {
    PlacedPart pp;
    pp.part = &part;
    pp.rotation = angle;
    pp.pos = pos;
    real ca = std::cos(angle), sa = std::sin(angle);
    auto xform = [&](const Loop& l) {
        Loop out;
        out.curves.reserve(l.curves.size());
        for (const Curve& c : l.curves)
            out.curves.push_back(transform_curve(c, ca, sa, pos));
        return out;
    };
    pp.loops.push_back(xform(part.outer));
    for (const Loop& h : part.holes) pp.loops.push_back(xform(h));
    pp.box = loops_bbox(pp.loops);
    pp.curve_boxes.reserve(8);
    for (const Loop& l : pp.loops)
        for (const Curve& c : l.curves)
            pp.flat_curves.push_back(c),
            pp.curve_boxes.push_back(curve_bbox(c));
    SolidPart solid{&pp.loops.front(), {}};
    for (size_t i = 1; i < pp.loops.size(); ++i)
        solid.holes.push_back(&pp.loops[i]);
    pp.material_point = representative_material_point(solid);
    return pp;
}

// Holds all placed parts and accelerates collision queries.
class CollisionWorld {
public:
    void reset(real clearance, real cell) {
        clearance_ = clearance;
        hash_.reset(cell);
        placed_.clear();
        curve_counter_ = 0;
    }

    const std::vector<PlacedPart>& placed() const { return placed_; }

    // Register an already-feasible part; rebuilds its hash entries.
    void add(const PlacedPart& pp) {
        std::uint32_t pid = static_cast<std::uint32_t>(placed_.size());
        placed_.push_back(pp);
        for (const Loop& l : pp.loops)
            for (const Curve& c : l.curves) {
                CurveEntry e{curve_bbox(c), pid, curve_counter_++};
                hash_.insert(e);
            }
    }

    // Exact feasibility of a candidate part against every placed part and
    // the strip boundaries.
    bool feasible(const PlacedPart& cand, real strip_width) const {
        if (!within_strip(cand, strip_width)) return false;
        bool ok = true;
        std::vector<std::uint32_t> seen;
        hash_.query(cand.box, clearance_, [&](const CurveEntry& e) {
            if (!ok) return;
            if (std::find(seen.begin(), seen.end(), e.part_id) != seen.end())
                return;  // one verdict per neighbouring part
            seen.push_back(e.part_id);
            const PlacedPart& other = placed_[e.part_id];
            if (!pair_feasible(cand, other)) ok = false;
        });
        return ok;
    }

    bool within_strip(const PlacedPart& pp, real strip_width) const {
        real m = clearance_;
        if (pp.box.miny < m - EPS) return false;
        if (pp.box.maxy > strip_width - m + EPS) return false;
        if (pp.box.minx < m - EPS) return false;
        return true;
    }

    // Whether the candidate bbox overlaps any stored curve bbox inflated by
    // the clearance. False => guaranteed feasible by broadphase alone.
    bool broadphase_hits(const BBox& b) const {
        bool hit = false;
        hash_.query(b, clearance_, [&](const CurveEntry&) { hit = true; });
        return hit;
    }

private:
    static const std::vector<Curve>& all_curves(const PlacedPart& p) noexcept {
        return p.flat_curves;
    }

    bool pair_feasible(const PlacedPart& a, const PlacedPart& b) const {
        // Fast reject: disjoint bounding boxes (inflated by clearance) cannot
        // interact, so no topological work is needed.
        if (a.box.maxx < b.box.minx - clearance_ - EPS ||
            a.box.minx > b.box.maxx + clearance_ + EPS ||
            a.box.maxy < b.box.miny - clearance_ - EPS ||
            a.box.miny > b.box.maxy + clearance_ + EPS)
            return true;
        real min_d = std::numeric_limits<real>::infinity();
        // Flattened curves with cached bboxes; early-exit on the first
        // transverse crossing or clearance violation.
        const std::vector<Curve>& ac = all_curves(a);
        const std::vector<Curve>& bc = all_curves(b);
        for (std::size_t i = 0; i < ac.size(); ++i) {
            const BBox& cab = a.curve_boxes[i];
            for (std::size_t j = 0; j < bc.size(); ++j) {
                const BBox& cb = b.curve_boxes[j];
                if (cb.maxx < cab.minx - clearance_ ||
                    cb.minx > cab.maxx + clearance_ ||
                    cb.maxy < cab.miny - clearance_ ||
                    cb.miny > cab.maxy + clearance_)
                    continue;
                if (curves_cross(ac[i], bc[j])) return false;
                real d = min_curve_distance(ac[i], bc[j]);
                if (d < min_d) {
                    min_d = d;
                    // Cannot conclude clearance failure yet for nesting, but a
                    // negative distance with crossing already handled above.
                }
            }
        }

        SolidPart sa{&a.loops.front(), {}};
        SolidPart sb{&b.loops.front(), {}};
        for (size_t i = 1; i < a.loops.size(); ++i)
            sa.holes.push_back(&a.loops[i]);
        for (size_t i = 1; i < b.loops.size(); ++i)
            sb.holes.push_back(&b.loops[i]);
        // Cheap O(1) representative-point test first: catches containment,
        // coincidence, and most partial overlaps. The full vertex sweep runs
        // only when one bbox is nested inside the other (edge contacts).
        if (point_in_material(a.material_point, sb) ||
            point_in_material(b.material_point, sa))
            return false;
        // Full vertex-containment sweep. Needed for partial overlaps where
        // neither bbox contains the other (e.g. intersecting circles); the
        // representative-point gate above only catches deep containment.
        if (solids_area_overlap(sa, sb)) return false;

        // Round-off slack: a small relative margin that is always well below
        // the 1e-11 interference contract, even at unit feature size. A true
        // 5e-12 intrusion stays rejected while exact-clearance contacts pass.
        real scale = std::max(real(1), std::max(norm_scale(a), norm_scale(b)));
        real slack = 1.0e-13L * scale;
        slack = std::min(slack, 2.0e-12L);

        // Sub-resolution parallel intrusion: when boundaries touch (min
        // distance zero) but no vertex is strictly interior, compare the side
        // of each collinear edge on which the two solids lie. Face-to-face
        // contact (opposite sides) is legal; same-side means area overlap.
        if (min_d <= slack) {
            for (std::size_t i = 0; i < ac.size(); ++i) {
                if (ac[i].is_arc) continue;
                for (std::size_t j = 0; j < bc.size(); ++j) {
                    if (bc[j].is_arc) continue;
                    if (seg_collinear_overlap(ac[i].a, ac[i].b,
                                              bc[j].a, bc[j].b) <= 1.0e-12L)
                        continue;
                    Vec2 dir = normalize(ac[i].b - ac[i].a);
                    Vec2 normal = perp(dir);
                    Vec2 ma = curve_midpoint(ac[i]);
                    Vec2 mb = curve_midpoint(bc[j]);
                    // Interior direction of each solid at its own edge.
                    Vec2 in_a = a.material_point - ma;
                    Vec2 in_b = b.material_point - mb;
                    if (dot(in_a, normal) * dot(in_b, normal) > 0)
                        return false;  // same side => intrusion
                }
            }
        }

        if (min_d == std::numeric_limits<real>::infinity()) return true;
        // External or hole-nest: every boundary pair keeps the clearance.
        // A small scale-aware slack absorbs floating-point round-off while
        // keeping residual interference below the 1e-11 requirement.
        return min_d + slack >= clearance_;
    }

    static real norm_scale(const PlacedPart& p) noexcept {
        return std::max(std::abs(p.box.maxx),
                        std::max(std::abs(p.box.maxy), real(1)));
    }

    real clearance_ = 0;
    SpatialHash hash_;
    std::vector<PlacedPart> placed_;
    std::uint32_t curve_counter_ = 0;
};

}  // namespace cnested::detail
