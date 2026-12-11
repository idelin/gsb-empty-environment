#include <cstdio>
#include "cnested/nesting.h"
#include "cnested/collision.h"
using namespace cnested;
using namespace cnested::detail;

static Curve sg(Vec2 a, Vec2 b) { Curve c; c.a=a; c.b=b; c.is_arc=false; return c; }
Loop rect(real x0, real y0, real x1, real y1) {
  return Loop{{sg({x0,y0},{x1,y0}), sg({x1,y0},{x1,y1}),
               sg({x1,y1},{x0,y1}), sg({x0,y1},{x0,y0})}};
}

int main() {
  // Zero clearance: tangent boxes must be accepted and report exact 0 gap.
  Part p; p.outer = rect(0,0,1,1); p.allowed_rotations={0};
  CollisionWorld w; w.reset(0, 1.0);
  w.add(make_placed(p, 0, {0,0}));
  PlacedPart touching = make_placed(p, 0, {1,0});
  std::printf("tangent accepted=%d (want 1)\n", (int)w.feasible(touching, 10));
  // Measure the actual residual gap for a micro-overlap probe.
  PlacedPart overlap = make_placed(p, 0, {1 - 5e-12L, 0});
  std::printf("5e-12 overlap rejected=%d (want 1)\n", (int)!w.feasible(overlap, 10));
  PlacedPart base = make_placed(p, 0, {0,0});
  real omd = std::numeric_limits<real>::infinity();
  for (auto& la : overlap.loops) for (auto& ca : la.curves)
    for (auto& lb : base.loops) for (auto& cb : lb.curves)
      omd = std::min(omd, min_curve_distance(ca, cb));
  std::printf("overlap min distance=%.3Le\n", omd);
  SolidPart sa{&overlap.loops[0],{}}, sb{&base.loops[0],{}};
  std::printf("repA in B=%d repB in A=%d area_overlap=%d\n",
    (int)point_in_material(overlap.material_point, sb),
    (int)point_in_material(base.material_point, sa),
    (int)solids_area_overlap(sa, sb));
  std::printf("repA=(%.15Le,%.15Le)\n", overlap.material_point.x, overlap.material_point.y);
  // Arc tangency precision: two circles radius 1 tangent at one point.
  Loop c1, c2;
  Vec2 L{-1,0}, R{1,0}, O{0,0};
  c1.curves = {Curve{L,R,O,true,true}, Curve{R,L,O,true,true}};
  Vec2 L2{1,0}, R2{3,0}, O2{2,0};
  c2.curves = {Curve{L2,R2,O2,true,true}, Curve{R2,L2,O2,true,true}};
  real md = std::numeric_limits<real>::infinity();
  for (auto& a : c1.curves) for (auto& b : c2.curves)
    md = std::min(md, min_curve_distance(a,b));
  std::printf("tangent circles min distance=%.3Le (want ~0)\n", md);
  return 0;
}
