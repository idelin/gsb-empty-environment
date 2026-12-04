#include "ptan/SparseBitVector.h"

#include "test_framework.hpp"

#include <vector>

PTAN_TEST(sparse_bitvector_set_test_union_iteration) {
  ptan::SparseBitVector bits;
  PTAN_CHECK(bits.empty());
  PTAN_CHECK(bits.count() == 0U);

  PTAN_CHECK(bits.set(3U));
  PTAN_CHECK(!bits.set(3U));
  PTAN_CHECK(bits.test(3U));
  PTAN_CHECK(!bits.test(4U));

  // Cross a 64-bit word boundary.
  PTAN_CHECK(bits.set(63U));
  PTAN_CHECK(bits.set(64U));
  PTAN_CHECK(bits.set(200U));
  PTAN_CHECK(bits.count() == 4U);

  const std::vector<uint32_t> expected{3U, 63U, 64U, 200U};
  PTAN_CHECK(bits.toVector() == expected);

  ptan::SparseBitVector other;
  other.set(64U);
  other.set(201U);
  PTAN_CHECK(bits.intersects(other));
  PTAN_CHECK(other.unionWith(bits)); // other gains 3, 63, 200
  PTAN_CHECK(other.count() == 5U);
  PTAN_CHECK(other.toVector() ==
             (std::vector<uint32_t>{3U, 63U, 64U, 200U, 201U}));

  ptan::SparseBitVector disjoint;
  disjoint.set(1000U);
  PTAN_CHECK(!bits.intersects(disjoint));
  PTAN_CHECK(bits.unionWith(disjoint));
  PTAN_CHECK(bits.test(1000U));

  PTAN_CHECK(bits.reset(200U));
  PTAN_CHECK(!bits.test(200U));
  PTAN_CHECK(!bits.reset(200U));
  bits.clear();
  PTAN_CHECK(bits.empty());
}

PTAN_TEST(sparse_bitvector_union_change_detection) {
  ptan::SparseBitVector a;
  ptan::SparseBitVector b;
  a.set(1U);
  b.set(1U);
  b.set(2U);
  PTAN_CHECK(!a.unionWith(a));
  PTAN_CHECK(a.unionWith(b));
  PTAN_CHECK(!a.unionWith(b));
  PTAN_CHECK(a.equals(b));
}
