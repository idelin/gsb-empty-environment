#include "test_framework.hpp"
#include "xfrm_audit/cube.hpp"

using xfrm::Cube;
using xfrm::Dir;
using xfrm::U128;

namespace {

Cube unit_cube() {
  Cube c;  // full space
  c.src_lo = U128{0, 0};
  c.src_hi = U128::all_ones();
  c.dst_lo = U128{0, 0};
  c.dst_hi = U128::all_ones();
  c.v6 = true;
  return c;
}

bool contains_point(const Cube& c, U128 src, U128 dst, std::uint32_t proto,
                    std::uint32_t sport, std::uint32_t dport) {
  return c.src_lo <= src && src <= c.src_hi && c.dst_lo <= dst &&
         dst <= c.dst_hi && c.proto_lo <= proto && proto <= c.proto_hi &&
         c.sport_lo <= sport && sport <= c.sport_hi && c.dport_lo <= dport &&
         dport <= c.dport_hi;
}

bool covered_by(const std::vector<Cube>& cs, U128 src, U128 dst,
                std::uint32_t proto, std::uint32_t sport, std::uint32_t dport) {
  for (const Cube& c : cs) {
    if (contains_point(c, src, dst, proto, sport, dport)) {
      return true;
    }
  }
  return false;
}

}  // namespace

TEST(cube_intersect_basic) {
  Cube a = unit_cube();
  a.src_lo = U128::from_u64(0);
  a.src_hi = U128::from_u64(10);
  Cube b = unit_cube();
  b.src_lo = U128::from_u64(5);
  b.src_hi = U128::from_u64(20);
  Cube c;
  CHECK(xfrm::intersect(a, b, c));
  CHECK(c.src_lo == U128::from_u64(5));
  CHECK(c.src_hi == U128::from_u64(10));

  b.src_lo = U128::from_u64(11);
  CHECK(!xfrm::intersect(a, b, c));
}

TEST(cube_intersect_dimensions) {
  Cube a = unit_cube();
  Cube b = unit_cube();
  b.dir = Dir::IN;
  Cube c;
  CHECK(!xfrm::intersect(a, b, c));  // direction mismatch

  b = unit_cube();
  b.v6 = false;
  CHECK(!xfrm::intersect(a, b, c));  // family mismatch

  b = unit_cube();
  a.mark_v = 0x10;
  a.mark_m = 0xFF;
  b.mark_v = 0x20;
  b.mark_m = 0xFF;
  CHECK(!xfrm::intersect(a, b, c));  // incompatible marks

  b.mark_v = 0x1F;
  b.mark_m = 0xF0;  // 0x10 & 0xF0 == 0x10, a: 0x10 & 0xF0 == 0x10 -> compatible
  CHECK(xfrm::intersect(a, b, c));
  CHECK(c.mark_m == 0xFF);
  CHECK(c.mark_v == 0x10);

  a = unit_cube();
  b = unit_cube();
  a.if_id = 0;
  b.if_id = 7;
  CHECK(xfrm::intersect(a, b, c));
  CHECK(c.if_id == 7);
  a.if_id = 8;
  CHECK(!xfrm::intersect(a, b, c));
}

TEST(cube_subtract_exact_2d) {
  // A = [0,10]x[0,10] on src x dst, B = [2,8]x[2,8].
  Cube a = unit_cube();
  a.src_lo = U128::from_u64(0);
  a.src_hi = U128::from_u64(10);
  a.dst_lo = U128::from_u64(0);
  a.dst_hi = U128::from_u64(10);
  Cube b = a;
  b.src_lo = U128::from_u64(2);
  b.src_hi = U128::from_u64(8);
  b.dst_lo = U128::from_u64(2);
  b.dst_hi = U128::from_u64(8);

  const std::vector<Cube> diff = xfrm::subtract(a, b);
  CHECK(!diff.empty());

  // No remainder point may lie inside B.
  for (std::uint64_t s = 0; s <= 10; ++s) {
    for (std::uint64_t d = 0; d <= 10; ++d) {
      const bool in_b = s >= 2 && s <= 8 && d >= 2 && d <= 8;
      const bool cov = covered_by(diff, U128::from_u64(s), U128::from_u64(d), 6,
                                  1000, 80);
      CHECK(cov == !in_b);
    }
  }
}

TEST(cube_subtract_disjoint_and_covered) {
  Cube a = unit_cube();
  a.src_lo = U128::from_u64(0);
  a.src_hi = U128::from_u64(10);
  Cube b = a;
  b.src_lo = U128::from_u64(20);
  b.src_hi = U128::from_u64(30);
  std::vector<Cube> diff = xfrm::subtract(a, b);
  CHECK(diff.size() == 1);  // disjoint: a survives whole

  b = unit_cube();  // covers everything
  diff = xfrm::subtract(a, b);
  CHECK(diff.empty());
}

TEST(cube_subtract_ports_proto) {
  Cube a = unit_cube();
  a.proto_lo = 6;
  a.proto_hi = 6;
  a.dport_lo = 0;
  a.dport_hi = 100;
  Cube b = a;
  b.dport_lo = 20;
  b.dport_hi = 80;
  const std::vector<Cube> diff = xfrm::subtract(a, b);
  CHECK(diff.size() == 2);
  CHECK(covered_by(diff, U128{0, 0}, U128{0, 0}, 6, 5000, 10));
  CHECK(covered_by(diff, U128{0, 0}, U128{0, 0}, 6, 5000, 90));
  CHECK(!covered_by(diff, U128{0, 0}, U128{0, 0}, 6, 5000, 50));
  CHECK(!covered_by(diff, U128{0, 0}, U128{0, 0}, 17, 5000, 10));
}

TEST(cube_covers_check) {
  Cube sup = unit_cube();
  Cube sub = unit_cube();
  sub.src_lo = U128::from_u64(10);
  sub.src_hi = U128::from_u64(20);
  CHECK(xfrm::cube_covers(sup, sub));
  sup.src_hi = U128::from_u64(15);
  CHECK(!xfrm::cube_covers(sup, sub));
}
