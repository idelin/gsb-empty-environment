#include <chrono>
#include <cstdio>
#include <cstdlib>
#include "cnested/nesting.h"
#include "cnested/solver.h"
#include "cnested/collision.h"
using namespace cnested;
using namespace cnested::detail;
using clock_ = std::chrono::steady_clock;

static Curve seg(Vec2 a, Vec2 b) {
    Curve c; c.a = a; c.b = b; c.is_arc = false; return c;
}

// Naive O(n^2) broadphase baseline: every candidate curve against every
// placed curve, exactly the "test all pairs" approach from the problem.
class NaiveWorld {
public:
    void reset(real cl, real) { clearance_ = cl; placed_.clear(); }
    void add(const PlacedPart& pp) { placed_.push_back(pp); }
    const std::vector<PlacedPart>& placed() const { return placed_; }
    bool feasible(const PlacedPart& cand, real sw) const {
        if (cand.box.miny < clearance_ - EPS ||
            cand.box.maxy > sw - clearance_ + EPS ||
            cand.box.minx < clearance_ - EPS)
            return false;
        SolidPart cs{&cand.loops[0], {}};
        for (size_t i = 1; i < cand.loops.size(); ++i)
            cs.holes.push_back(&cand.loops[i]);
        for (const PlacedPart& q : placed_) {
            SolidPart qs{&q.loops[0], {}};
            for (size_t i = 1; i < q.loops.size(); ++i)
                qs.holes.push_back(&q.loops[i]);
            bool cross = false;
            real md = std::numeric_limits<real>::infinity();
            for (const Loop& la : cand.loops)
                for (const Curve& ca : la.curves)
                    for (const Loop& lb : q.loops)
                        for (const Curve& cb : lb.curves) {
                            if (curves_cross(ca, cb)) cross = true;
                            md = std::min(md, min_curve_distance(ca, cb));
                        }
            if (cross) return false;
            if (solids_area_overlap(cs, qs)) return false;
            if (md + EPS < clearance_) return false;
        }
        return true;
    }
private:
    real clearance_ = 0;
    std::vector<PlacedPart> placed_;
};

static NestingInput make_input(int n) {
    NestingInput in;
    in.strip_width = 120;
    in.clearance = 0.2;
    in.restarts = 1;
    for (int i = 0; i < n; ++i) {
        Part p;
        real w = 4 + (i % 5), h = 3 + ((i * 7) % 4);
        p.outer = Loop{{seg({0,0},{w,0}), seg({w,0},{w,h}),
                        seg({w,h},{0,h}), seg({0,h},{0,0})}};
        if (i % 3 == 0)
            p.holes.push_back(Loop{{seg({1,1},{w*0.6,1}),
                                    seg({w*0.6,1},{w*0.6,h*0.6}),
                                    seg({w*0.6,h*0.6},{1,h*0.6}),
                                    seg({1,h*0.6},{1,1})}});
        p.allowed_rotations = {0, PI / 2};
        in.parts.push_back(p);
    }
    return in;
}

// Mirrors the solver's candidate loop but with a pluggable world type, so the
// naive and accelerated paths evaluate identical placements.
template <class World>
static real run_world(const NestingInput& in) {
    World world;
    world.reset(in.clearance, in.strip_width * 0.25L);
    real front = 0;
    for (const Part& part : in.parts) {
        bool found = false;
        real best = std::numeric_limits<real>::infinity();
        Placement pick;
        for (real ang : part.allowed_rotations) {
            BBox rb;
            for (Vec2 q : local_boundary_points(part)) {
                Vec2 w = rotate(q, ang);
                if (!rb.valid) rb = BBox{w.x,w.y,w.x,w.y,true}; else rb.add(w);
            }
            if (rb.height() + 2 * in.clearance > in.strip_width + EPS)
                continue;
            std::vector<Vec2> cands;
            auto push = [&](Vec2 t) {
                if (std::isfinite(t.x) && std::isfinite(t.y)) cands.push_back(t);
            };
            Vec2 tr0{in.clearance - rb.minx, in.clearance - rb.miny};
            push(tr0);
            for (const PlacedPart& pp : world.placed()) {
                push({pp.box.maxx + in.clearance - rb.minx,
                      in.clearance - rb.miny});
                push({pp.box.minx - rb.minx,
                      pp.box.maxy + in.clearance - rb.miny});
            }
            for (Vec2 t : cands) {
                PlacedPart pp = make_placed(part, ang, t);
                if (!world.feasible(pp, in.strip_width)) continue;
                real score = pp.box.miny * 1e9L + pp.box.minx;
                if (score < best) { best = score; pick = {0, ang, t}; found = true; }
            }
        }
        if (!found) return std::numeric_limits<real>::infinity();
        world.add(make_placed(part, pick.rotation, pick.pos));
        front = std::max(front, world.placed().back().box.maxx);
    }
    return front + in.clearance;
}

int main(int argc, char** argv) {
    int n = argc > 1 ? std::atoi(argv[1]) : 200;
    NestingInput in = make_input(n);

    auto t0 = clock_::now();
    NestingResult r = nest(in);  // production accelerated solver
    auto t1 = clock_::now();
    real fast_len = r.length;

    real naive_len = fast_len;
    auto t2 = t1;
    if (!std::getenv("CNESTED_FAST_ONLY")) {
        naive_len = run_world<NaiveWorld>(in);
        t2 = clock_::now();
    }
    double fast_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    double naive_ms = std::chrono::duration<double, std::milli>(t2 - t1).count();
    std::printf("parts=%d\n", n);
    std::printf("spatial-hash: %.3f ms  length=%.6f\n", fast_ms,
                static_cast<double>(fast_len));
    if (!std::getenv("CNESTED_FAST_ONLY")) {
        std::printf("naive pairs : %.3f ms  length=%.6f\n", naive_ms,
                    static_cast<double>(naive_len));
        std::printf("speedup     : %.2fx\n", naive_ms / fast_ms);
    }
    return 0;
}
