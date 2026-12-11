#pragma once

#include <algorithm>
#include <cmath>
#include <numeric>

#include "collision.h"
#include "validate.h"

namespace cnested::detail {

// Local (untransformed) boundary points of a part.
inline std::vector<Vec2> local_boundary_points(const Part& part) {
    std::vector<Vec2> pts;
    auto eat_loop = [&](const Loop& l) {
        for (const Curve& c : l.curves) {
            pts.push_back(c.a);
            pts.push_back(curve_midpoint(c));
        }
    };
    eat_loop(part.outer);
    for (const Loop& h : part.holes) eat_loop(h);
    return pts;
}

inline BBox part_local_bbox(const Part& part) {
    BBox b;
    for (Vec2 p : local_boundary_points(part)) {
        if (!b.valid) b = BBox{p.x, p.y, p.x, p.y, true};
        else b.add(p);
    }
    return b;
}

// Deterministic splitmix PRNG for reproducible restarts.
class Rng {
public:
    explicit Rng(std::uint64_t seed) : state_(seed) {}
    std::uint64_t next() {
        std::uint64_t z = (state_ += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    real unit() { return real(next() >> 11) / real(1ull << 53); }
    std::size_t index(std::size_t n) { return n ? next() % n : 0; }
private:
    std::uint64_t state_;
};

struct SolverConfig {
    real strip_width = 0;
    real clearance = 0;
    int restarts = 6;
    std::uint64_t seed = 0;
};

class NestingSolver {
public:
    NestingSolver(const NestingInput& input)
        : input_(input),
          cfg_{input.strip_width, input.clearance, input.restarts, input.seed} {}

    Status validate() {
        if (cfg_.strip_width <= 0 || cfg_.clearance < 0)
            return Status::InvalidArgument;
        if (input_.parts.empty()) return Status::InvalidArgument;
        for (const Part& p : input_.parts) {
            if (p.allowed_rotations.empty()) return Status::NoAllowedRotation;
            if (!validate_loop(p.outer))
                return Status::SelfIntersectingOrInvalidLoop;
            if (!validate_hole_topology(p))
                return Status::InvalidHoleTopology;
            // At least one rotation must fit the strip width.
            bool fits = false;
            for (real ang : p.allowed_rotations) {
                BBox b = rotated_bbox(p, ang);
                if (b.height() + 2 * cfg_.clearance <= cfg_.strip_width + EPS)
                    fits = true;
            }
            if (!fits) return Status::DoesNotFitStripWidth;
        }
        return Status::Ok;
    }

    real total_material_area() const {
        real area = 0;
        for (const Part& p : input_.parts) {
            real a = std::abs(loop_signed_area(p.outer));
            for (const Loop& h : p.holes) a -= std::abs(loop_signed_area(h));
            area += a;
        }
        return area;
    }

    NestingResult run() {
        NestingResult best;
        best.status = Status::Ok;
        best.length = std::numeric_limits<real>::infinity();
        Rng rng(cfg_.seed);

        std::vector<std::size_t> order(input_.parts.size());
        std::iota(order.begin(), order.end(), std::size_t{0});

        for (int restart = 0; restart < std::max(1, cfg_.restarts); ++restart) {
            std::vector<std::size_t> ord = order;
            if (restart == 0) {
                std::sort(ord.begin(), ord.end(), [&](std::size_t i, std::size_t j) {
                    real pi = part_priority(input_.parts[i]);
                    real pj = part_priority(input_.parts[j]);
                    if (pi != pj) return pi > pj;
                    return i < j;
                });
            } else {
                // Deterministic perturbed ordering. Random weights are drawn
                // once up-front so the comparator stays a strict weak order
                // (a comparator that mutates RNG state is undefined and can
                // corrupt the sort).
                std::vector<real> weight(input_.parts.size());
                for (std::size_t k = 0; k < weight.size(); ++k)
                    weight[k] = part_priority(input_.parts[k]) *
                                (0.85L + 0.3L * rng.unit());
                std::sort(ord.begin(), ord.end(),
                          [&](std::size_t i, std::size_t j) {
                              if (weight[i] != weight[j])
                                  return weight[i] > weight[j];
                              return i < j;
                          });
            }
            TrialResult tr = run_trial(ord);
            if (tr.length < best.length) {
                best.length = tr.length;
                best.placements = std::move(tr.placements);
            }
        }
        best.material_area = total_material_area();
        best.utilization = best.material_area /
                           (best.length * cfg_.strip_width);
        return best;
    }

private:
    struct TrialResult {
        real length = 0;
        std::vector<Placement> placements;
    };

    real part_priority(const Part& p) const {
        real area = std::abs(loop_signed_area(p.outer));
        for (const Loop& h : p.holes) area -= std::abs(loop_signed_area(h));
        // Larger, taller parts first.
        BBox b = part_local_bbox(p);
        return area * (1 + b.height() / cfg_.strip_width);
    }

    static BBox rotated_bbox(const Part& p, real angle) {
        real ca = std::cos(angle), sa = std::sin(angle);
        BBox b;
        for (Vec2 q : local_boundary_points(p)) {
            Vec2 w = rotate(q, ca, sa);
            if (!b.valid) b = BBox{w.x, w.y, w.x, w.y, true};
            else b.add(w);
        }
        return b;
    }

    // Build candidate translations for one rotation of a part. The geometry
    // is parameterised by its rotated bounding box extrema so that side/stack
    // contacts are exact; additional feature seeds enable interlocking and
    // hole nesting.
    std::vector<Vec2> build_candidates(const Part& part, real angle,
                                       const CollisionWorld& world) {
        std::vector<Vec2> out;
        BBox rb = rotated_bbox(part, angle);
        real cl = cfg_.clearance;
        auto push = [&](Vec2 tr) {
            if (std::isfinite(tr.x) && std::isfinite(tr.y)) out.push_back(tr);
        };
        // Translation that puts the rotated box's lower-left at (x, y).
        auto at = [&](real x, real y) {
            return Vec2{x - rb.minx, y - rb.miny};
        };
        real floor_y = cl;
        real ceil_y = cfg_.strip_width - cl;

        // Floor / left-edge anchors.
        push(at(cl, floor_y));
        push(at(cl, ceil_y - rb.height()));

        std::vector<Vec2> rlocal;
        for (Vec2 q : local_boundary_points(part))
            rlocal.push_back(rotate(q, std::cos(angle), std::sin(angle)));
        const std::size_t kFeat = 3;
        if (rlocal.size() > kFeat) {
            std::vector<Vec2> trimmed;
            for (std::size_t i = 0; i < kFeat; ++i)
                trimmed.push_back(rlocal[i * rlocal.size() / kFeat]);
            rlocal.swap(trimmed);
        }

        for (const PlacedPart& pp : world.placed()) {
            // Exact bbox side contacts (resting on the floor).
            push(at(pp.box.maxx + cl, floor_y));                 // to the right
            push(at(pp.box.minx - cl - rb.width(), floor_y));    // to the left
            // Exact vertical stack over each edge of the placed part.
            for (real sx : {pp.box.minx, pp.box.maxx}) {
                push(at(sx, pp.box.maxy + cl));
                push(at(sx - rb.width(), pp.box.maxy + cl));
            }
            // Concavity interlocking: align a small set of extrema boundary
            // features rather than every sample, keeping seed count bounded.
            // Only the two lower corners seed interlock; upper corners are
            // reached via the vertical-stack seeds, avoiding duplication.
            const Vec2 anchors[2] = {
                {pp.box.minx, pp.box.miny}, {pp.box.maxx, pp.box.miny}};
            for (Vec2 w : anchors) {
                for (Vec2 r : rlocal) {
                    real tx = w.x - r.x;
                    push(Vec2{tx, (w.y + cl) - r.y});
                }
            }
            // Hole-nesting seeds: centroid the candidate inside each hole.
            for (std::size_t hi = 1; hi < pp.loops.size(); ++hi) {
                Vec2 c = loop_centroid(pp.loops[hi]);
                push(at(c.x - rb.width() * 0.5L, c.y - rb.height() * 0.5L));
            }
        }

        // Keep guaranteed-feasible floor anchors separate so truncation of
        // contact seeds can never remove the fallback.
        std::vector<Vec2> fallbacks;
        fallbacks.push_back(at(cl, floor_y));
        fallbacks.push_back(at(current_front(world) + cl, floor_y));

        sort_and_dedup(out);
        // Score-prioritized truncation: keep the most bottom-left promising
        // translations rather than arbitrary ones when over budget.
        std::sort(out.begin(), out.end(), [&](Vec2 t1, Vec2 t2) {
            BBox b1{rb.minx + t1.x, rb.miny + t1.y,
                    rb.maxx + t1.x, rb.maxy + t1.y, true};
            BBox b2{rb.minx + t2.x, rb.miny + t2.y,
                    rb.maxx + t2.x, rb.maxy + t2.y, true};
            return box_score(b1) < box_score(b2);
        });
        const std::size_t kMax = 160;
        if (out.size() > kMax) out.resize(kMax);
        for (Vec2 fb : fallbacks)
            if (std::none_of(out.begin(), out.end(),
                             [&](Vec2 t) { return dist(t, fb) <= EPS; }))
                out.push_back(fb);
        return out;
    }

    static Vec2 loop_centroid(const Loop& l) {
        real sx = 0, sy = 0, n = 0;
        for (const Curve& c : l.curves) {
            Vec2 m = curve_midpoint(c);
            sx += m.x; sy += m.y; ++n;
        }
        return Vec2{sx / n, sy / n};
    }

    real current_front(const CollisionWorld& world) const {
        real front = 0;
        for (const PlacedPart& pp : world.placed())
            front = std::max(front, pp.box.maxx);
        return front;
    }

    static void sort_and_dedup(std::vector<Vec2>& pts) {
        std::sort(pts.begin(), pts.end(), [](Vec2 a, Vec2 b) {
            if (a.x != b.x) return a.x < b.x;
            return a.y < b.y;
        });
        pts.erase(std::unique(pts.begin(), pts.end(),
                              [](Vec2 a, Vec2 b) {
                                  return dist(a, b) <= EPS;
                              }),
                  pts.end());
    }

    static void sort_scalars(std::vector<real>& v) {
        std::sort(v.begin(), v.end());
        v.erase(std::unique(v.begin(), v.end(),
                            [](real a, real b) { return std::abs(a - b) <= EPS; }),
                v.end());
    }

    TrialResult run_trial(const std::vector<std::size_t>& order) {
        TrialResult tr;
        // Spatial cell ~ typical part size for broadphase efficiency.
        real cell = cfg_.strip_width * 0.25L;
        CollisionWorld world;
        world.reset(cfg_.clearance, std::max(cell, real(0.1)));

        for (std::size_t idx : order) {
            const Part& part = input_.parts[idx];
            Placement chosen;
            chosen.part_index = idx;
            bool found = false;
            real best_score = std::numeric_limits<real>::infinity();

            for (real angle : part.allowed_rotations) {
                BBox rb = rotated_bbox(part, angle);
                if (rb.height() + 2 * cfg_.clearance >
                    cfg_.strip_width + EPS)
                    continue;
                std::vector<Vec2> cands =
                    build_candidates(part, angle, world);
                for (Vec2 tr_pos : cands) {
                    BBox candidate_box{
                        rb.minx + tr_pos.x, rb.miny + tr_pos.y,
                        rb.maxx + tr_pos.x, rb.maxy + tr_pos.y, true};
                    real cscore = box_score(candidate_box);
                    // Candidates are score-sorted; once a feasible placement is
                    // locked, later ones cannot beat it, so stop this rotation.
                    if (found && cscore >= best_score) break;
                    // Cheap bbox rejection before transforming curves.
                    if (!world.broadphase_hits(candidate_box)) {
                        if (cscore < best_score) {
                            best_score = cscore;
                            chosen.rotation = angle;
                            chosen.pos = tr_pos;
                            found = true;
                        }
                        continue;
                    }
                    PlacedPart pp = make_placed(part, angle, tr_pos);
                    if (!world.feasible(pp, cfg_.strip_width)) continue;
                    if (cscore < best_score) {
                        best_score = cscore;
                        chosen.rotation = angle;
                        chosen.pos = tr_pos;
                        found = true;
                    }
                }
            }
            if (!found) {
                tr.length = std::numeric_limits<real>::infinity();
                tr.placements.clear();
                return tr;
            }
            world.add(make_placed(part, chosen.rotation, chosen.pos));
            tr.placements.push_back(chosen);
        }

        tr.length = current_front(world) + cfg_.clearance;
        return tr;
    }

    // Coil-aware bottom-left score (see box_score for the rationale).
    real box_score(const BBox& b) const {
        real band = std::max(cfg_.strip_width * 0.25L, real(1e-6));
        real col = std::floor(b.minx / band);
        return col * 1.0e12L + b.miny * 1.0e6L + b.minx;
    }

    const NestingInput& input_;
    SolverConfig cfg_;
};

}  // namespace cnested::detail
