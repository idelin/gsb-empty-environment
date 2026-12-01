#pragma once

#include <cstdint>
#include <utility>
#include <vector>

#include "xfrm_audit/model.hpp"

namespace xfrm {

// A multidimensional selector "cube": the Cartesian product of per-dimension
// constraints. IP dims are inclusive 128-bit intervals; proto/ports are
// inclusive integer ranges; mark is a (value, mask) subcube; if_id 0 and
// mark_m 0 act as wildcards.
struct Cube {
  U128 src_lo, src_hi;
  U128 dst_lo, dst_hi;
  bool v6 = false;  // address family (src/dst share it in XFRM selectors)
  std::uint32_t proto_lo = 0, proto_hi = 255;
  std::uint32_t sport_lo = 0, sport_hi = 0xFFFFu;
  std::uint32_t dport_lo = 0, dport_hi = 0xFFFFu;
  std::uint32_t mark_v = 0, mark_m = 0;
  std::uint32_t if_id = 0;
  Dir dir = Dir::OUT;
};

inline Cube cube_of(const Policy& p) {
  Cube c;
  c.src_lo = p.src.first();
  c.src_hi = p.src.last();
  c.dst_lo = p.dst.first();
  c.dst_hi = p.dst.last();
  c.v6 = p.src.v6;
  c.proto_lo = p.proto == 0 ? 0u : p.proto;
  c.proto_hi = p.proto == 0 ? 255u : p.proto;
  c.sport_lo = p.sport_lo;
  c.sport_hi = p.sport_hi;
  c.dport_lo = p.dport_lo;
  c.dport_hi = p.dport_hi;
  c.mark_v = p.mark_v;
  c.mark_m = p.mark_m;
  c.if_id = p.if_id;
  c.dir = p.dir;
  return c;
}

inline bool marks_compatible(std::uint32_t v1, std::uint32_t m1, std::uint32_t v2,
                             std::uint32_t m2) {
  return ((v1 ^ v2) & m1 & m2) == 0;
}

// True when mark constraint (cv, cm) fully covers (v, m).
inline bool mark_covers(std::uint32_t cv, std::uint32_t cm, std::uint32_t v,
                        std::uint32_t m) {
  return (cm & ~m) == 0 && ((v ^ cv) & cm) == 0;
}

// Intersection of two cubes; empty optional when they do not overlap.
inline bool intersect(const Cube& a, const Cube& b, Cube& out) {
  if (a.dir != b.dir || a.v6 != b.v6) {
    return false;
  }
  if (a.src_hi < b.src_lo || b.src_hi < a.src_lo || a.dst_hi < b.dst_lo ||
      b.dst_hi < a.dst_lo) {
    return false;
  }
  if (a.proto_hi < b.proto_lo || b.proto_hi < a.proto_lo ||
      a.sport_hi < b.sport_lo || b.sport_hi < a.sport_lo ||
      a.dport_hi < b.dport_lo || b.dport_hi < a.dport_lo) {
    return false;
  }
  if (!marks_compatible(a.mark_v, a.mark_m, b.mark_v, b.mark_m)) {
    return false;
  }
  if (a.if_id != 0 && b.if_id != 0 && a.if_id != b.if_id) {
    return false;
  }
  out = a;
  out.src_lo = a.src_lo < b.src_lo ? b.src_lo : a.src_lo;
  out.src_hi = b.src_hi < a.src_hi ? b.src_hi : a.src_hi;
  out.dst_lo = a.dst_lo < b.dst_lo ? b.dst_lo : a.dst_lo;
  out.dst_hi = b.dst_hi < a.dst_hi ? b.dst_hi : a.dst_hi;
  out.proto_lo = a.proto_lo < b.proto_lo ? b.proto_lo : a.proto_lo;
  out.proto_hi = b.proto_hi < a.proto_hi ? b.proto_hi : a.proto_hi;
  out.sport_lo = a.sport_lo < b.sport_lo ? b.sport_lo : a.sport_lo;
  out.sport_hi = b.sport_hi < a.sport_hi ? b.sport_hi : a.sport_hi;
  out.dport_lo = a.dport_lo < b.dport_lo ? b.dport_lo : a.dport_lo;
  out.dport_hi = b.dport_hi < a.dport_hi ? b.dport_hi : a.dport_hi;
  out.mark_m = a.mark_m | b.mark_m;
  out.mark_v = (a.mark_v & a.mark_m) | (b.mark_v & b.mark_m & ~a.mark_m);
  out.if_id = a.if_id != 0 ? a.if_id : b.if_id;
  return true;
}

// Subtract [blo, bhi] from [alo, ahi] (they must overlap): 0..2 remainders.
inline std::vector<std::pair<U128, U128>> sub_range(U128 alo, U128 ahi, U128 blo,
                                                    U128 bhi) {
  std::vector<std::pair<U128, U128>> r;
  if (blo > alo) {
    r.emplace_back(alo, blo - U128::from_u64(1));
  }
  if (bhi < ahi) {
    r.emplace_back(bhi + U128::from_u64(1), ahi);
  }
  return r;
}

inline std::vector<std::pair<std::uint32_t, std::uint32_t>> sub_range32(
    std::uint32_t alo, std::uint32_t ahi, std::uint32_t blo, std::uint32_t bhi) {
  std::vector<std::pair<std::uint32_t, std::uint32_t>> r;
  if (blo > alo) {
    r.emplace_back(alo, blo - 1);
  }
  if (bhi < ahi) {
    r.emplace_back(bhi + 1, ahi);
  }
  return r;
}

// Exact set difference a \ b as a list of disjoint cubes.
//
// Interval dimensions (src, dst, proto, sport, dport) are split exactly using
// the standard ordered decomposition: for dimension d the piece is
// (intersection of dims < d) x (a_d \ b_d) x (a's dims > d).
//
// mark/if_id are not interval spaces: when b only partially covers a's
// mark/if_id constraint we conservatively keep a's constraint in the
// remainder piece (may over-approximate, never under-approximate), which is
// the safe direction for a leak audit.
inline std::vector<Cube> subtract(const Cube& a, const Cube& b) {
  Cube c;
  if (!intersect(a, b, c)) {
    return {a};
  }
  std::vector<Cube> out;

  // Helper building a piece: dims "before" come from c, current from the
  // caller, dims "after" from a. Order: src, dst, proto, sport, dport,
  // mark, if_id.
  auto make_after_src = [&](Cube p) {
    p.dst_lo = a.dst_lo; p.dst_hi = a.dst_hi;
    p.proto_lo = a.proto_lo; p.proto_hi = a.proto_hi;
    p.sport_lo = a.sport_lo; p.sport_hi = a.sport_hi;
    p.dport_lo = a.dport_lo; p.dport_hi = a.dport_hi;
    p.mark_v = a.mark_v; p.mark_m = a.mark_m;
    p.if_id = a.if_id;
    return p;
  };
  auto make_after_dst = [&](Cube p) {
    p.proto_lo = a.proto_lo; p.proto_hi = a.proto_hi;
    p.sport_lo = a.sport_lo; p.sport_hi = a.sport_hi;
    p.dport_lo = a.dport_lo; p.dport_hi = a.dport_hi;
    p.mark_v = a.mark_v; p.mark_m = a.mark_m;
    p.if_id = a.if_id;
    return p;
  };
  auto make_after_proto = [&](Cube p) {
    p.sport_lo = a.sport_lo; p.sport_hi = a.sport_hi;
    p.dport_lo = a.dport_lo; p.dport_hi = a.dport_hi;
    p.mark_v = a.mark_v; p.mark_m = a.mark_m;
    p.if_id = a.if_id;
    return p;
  };
  auto make_after_sport = [&](Cube p) {
    p.dport_lo = a.dport_lo; p.dport_hi = a.dport_hi;
    p.mark_v = a.mark_v; p.mark_m = a.mark_m;
    p.if_id = a.if_id;
    return p;
  };
  auto make_after_dport = [&](Cube p) {
    p.mark_v = a.mark_v; p.mark_m = a.mark_m;
    p.if_id = a.if_id;
    return p;
  };
  auto make_after_mark = [&](Cube p) {
    p.if_id = a.if_id;
    return p;
  };

  for (const auto& r : sub_range(a.src_lo, a.src_hi, c.src_lo, c.src_hi)) {
    Cube p = c;
    p.src_lo = r.first;
    p.src_hi = r.second;
    out.push_back(make_after_src(p));
  }
  for (const auto& r : sub_range(a.dst_lo, a.dst_hi, c.dst_lo, c.dst_hi)) {
    Cube p = c;
    p.dst_lo = r.first;
    p.dst_hi = r.second;
    out.push_back(make_after_dst(p));
  }
  for (const auto& r : sub_range32(a.proto_lo, a.proto_hi, c.proto_lo, c.proto_hi)) {
    Cube p = c;
    p.proto_lo = r.first;
    p.proto_hi = r.second;
    out.push_back(make_after_proto(p));
  }
  for (const auto& r : sub_range32(a.sport_lo, a.sport_hi, c.sport_lo, c.sport_hi)) {
    Cube p = c;
    p.sport_lo = r.first;
    p.sport_hi = r.second;
    out.push_back(make_after_sport(p));
  }
  for (const auto& r : sub_range32(a.dport_lo, a.dport_hi, c.dport_lo, c.dport_hi)) {
    Cube p = c;
    p.dport_lo = r.first;
    p.dport_hi = r.second;
    out.push_back(make_after_dport(p));
  }
  if (!mark_covers(b.mark_v, b.mark_m, a.mark_v, a.mark_m)) {
    Cube p = c;
    p.mark_v = a.mark_v;
    p.mark_m = a.mark_m;
    out.push_back(make_after_mark(p));
  }
  if (b.if_id != 0 && a.if_id == 0) {
    Cube p = c;
    p.if_id = 0;
    out.push_back(p);
  }
  return out;
}

inline std::vector<Cube> subtract_all(std::vector<Cube> cubes, const Cube& b) {
  std::vector<Cube> out;
  for (const Cube& c : cubes) {
    std::vector<Cube> r = subtract(c, b);
    out.insert(out.end(), r.begin(), r.end());
  }
  return out;
}

// True when every dimension of `sub` is covered by `super`.
inline bool cube_covers(const Cube& super, const Cube& sub) {
  if (super.dir != sub.dir || super.v6 != sub.v6) {
    return false;
  }
  if (!(super.src_lo <= sub.src_lo && sub.src_hi <= super.src_hi)) {
    return false;
  }
  if (!(super.dst_lo <= sub.dst_lo && sub.dst_hi <= super.dst_hi)) {
    return false;
  }
  if (!(super.proto_lo <= sub.proto_lo && sub.proto_hi <= super.proto_hi)) {
    return false;
  }
  if (!(super.sport_lo <= sub.sport_lo && sub.sport_hi <= super.sport_hi)) {
    return false;
  }
  if (!(super.dport_lo <= sub.dport_lo && sub.dport_hi <= super.dport_hi)) {
    return false;
  }
  if (!mark_covers(super.mark_v, super.mark_m, sub.mark_v, sub.mark_m)) {
    return false;
  }
  if (super.if_id != 0 && super.if_id != sub.if_id) {
    return false;
  }
  return true;
}

}  // namespace xfrm
