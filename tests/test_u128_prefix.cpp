#include "test_framework.hpp"
#include "xfrm_audit/prefix.hpp"

using xfrm::Prefix;
using xfrm::U128;

TEST(u128_arithmetic) {
  const U128 max = U128::all_ones();
  const U128 one = U128::from_u64(1);
  CHECK((max + one).is_zero());            // wraps
  CHECK(U128{0, 0} - one == max);          // borrow wraps
  CHECK(U128{1, 0} - one == U128{0, ~std::uint64_t{0}});
  CHECK((U128{0, 1} << 64) == U128{1, 0});
  CHECK((U128{1, 0} >> 64) == U128{0, 1});
  CHECK((U128{0, 3} << 63) == U128{1, std::uint64_t{1} << 63});
  CHECK(U128{5, 5} < U128{6, 0});
  CHECK(U128{5, 5} < U128{5, 6});
  CHECK(xfrm::ctz(U128{0, 0}) == 128);
  CHECK(xfrm::ctz(U128{0, 8}) == 3);
  CHECK(xfrm::ctz(U128{1, 0}) == 64);
  CHECK(xfrm::bitlen(U128{0, 0}) == 0);
  CHECK(xfrm::bitlen(U128{0, 1}) == 1);
  CHECK(xfrm::bitlen(U128{1, 0}) == 65);
}

TEST(prefix_bounds_v4) {
  const Prefix p = Prefix::from_v4(0x0A000000u, 8);  // 10.0.0.0/8
  CHECK(p.first() == U128::from_u64(0x0A000000u));
  CHECK(p.last() == U128::from_u64(0x0AFFFFFFu));
  CHECK(p.contains(U128::from_u64(0x0A0A0A0Au)));
  CHECK(!p.contains(U128::from_u64(0x0B000000u)));
  CHECK(p.covers(Prefix::from_v4(0x0A010000u, 24)));
  CHECK(!Prefix::from_v4(0x0A010000u, 24).covers(p));
  CHECK(p.overlaps(Prefix::from_v4(0x0A010000u, 24)));
  CHECK(!p.overlaps(Prefix::from_v4(0xC0A80000u, 16)));
}

TEST(prefix_bounds_v6) {
  const Prefix p = Prefix::from_v6(U128{0x20010db800000000ull, 0}, 32);  // 2001:db8::/32
  CHECK(p.first() == U128{0x20010db800000000ull, 0});
  CHECK(p.last() == U128{0x20010db8ffffffffull, ~std::uint64_t{0}});
  CHECK(p.contains(U128{0x20010db800000000ull, 42}));
  CHECK(!p.contains(U128{0x20010db900000000ull, 0}));
}

TEST(interval_to_prefixes_v4) {
  // 10.0.0.1 .. 10.0.0.254
  const auto ps = xfrm::interval_to_prefixes(U128::from_u64(0x0A000001u),
                                             U128::from_u64(0x0A0000FEu), false);
  // Minimal cover of 1..254 is 14 prefixes.
  CHECK(ps.size() == 14);
  // Reassemble and verify exact coverage.
  std::uint64_t expect = 0x0A000001u;
  for (const Prefix& p : ps) {
    CHECK(p.first().lo == expect);
    expect = p.last().lo + 1;
  }
  CHECK(expect == 0x0A0000FFu);
}

TEST(interval_to_prefixes_full_spaces) {
  const auto v4 = xfrm::interval_to_prefixes(U128::from_u64(0),
                                             U128::from_u64(0xFFFFFFFFu), false);
  CHECK(v4.size() == 1);
  CHECK(v4[0] == Prefix::from_v4(0, 0));

  const auto v6 = xfrm::interval_to_prefixes(U128{0, 0}, U128::all_ones(), true);
  CHECK(v6.size() == 1);
  CHECK(v6[0].len == 0 && v6[0].v6);
}

TEST(prefix_to_string) {
  CHECK(xfrm::to_string(Prefix::from_v4(0xC0A80100u, 24)) == "192.168.1.0/24");
  CHECK(xfrm::to_string(Prefix::from_v6(U128{0x20010db800000000ull, 0}, 32)) ==
        "2001:db8::/32");
}
