#include "mpk_audit/mpk_audit.hpp"
#include "test_framework.hpp"

using namespace mpk_audit;

TEST_CASE(pte_fields_round_trip) {
  const u64 pte = makePteFlags(true, true, true, false, 9, true);
  CHECK(ptePresent(pte));
  CHECK(pteWritable(pte));
  CHECK(pteUser(pte));
  CHECK(!ptePageSize(pte));
  CHECK(pteNoExecute(pte));
  CHECK_EQ(ptePkey(pte), 9U);

  const u64 read_only = makePteFlags(true, false, true, true, 15, false);
  CHECK(!pteWritable(read_only));
  CHECK(ptePageSize(read_only));
  CHECK(!pteNoExecute(read_only));
  CHECK_EQ(ptePkey(read_only), 15U);
}

TEST_CASE(pte_pkey_uses_bits_62_59) {
  // Build an entry whose key field is set directly to prove bit placement.
  u64 pte = 0;
  pte |= (1ULL << kPtePresent);
  pte |= static_cast<u64>(0xAULL) << kPtePkeyLow; // 1010b -> key 10.
  pte |= 1ULL << kPteNoExecute;
  CHECK_EQ(ptePkey(pte), 10U);
  CHECK(pteNoExecute(pte));
  CHECK(ptePresent(pte));
}

TEST_CASE(little_endian_decoding) {
  const u8 bytes[8] = {0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80};
  const u64 pte = loadLe64(bytes);
  CHECK(ptePresent(pte));
  CHECK(pteNoExecute(pte));
  CHECK(!pteWritable(pte));

  const u8 pkru_bytes[4] = {0x05, 0x00, 0x00, 0x00};
  const Pkru pkru(loadLe32(pkru_bytes)); // bits 0 and 2 -> AD_0, AD_1.
  CHECK(pkru.accessDisabled(0));
  CHECK(pkru.accessDisabled(1));
  CHECK(!pkru.accessDisabled(2));
}

TEST_CASE(pkru_domain_semantics) {
  Pkru pkru = Pkru::allowAll();
  CHECK(!pkru.accessDisabled(3));
  CHECK(!pkru.writeDisabled(3));

  pkru.setWriteDisabled(3, true);
  CHECK(!pkru.accessDisabled(3));
  CHECK(pkru.writeDisabled(3));

  pkru.setAccessDisabled(3, true);
  CHECK(pkru.accessDisabled(3));
  CHECK(pkru.writeDisabled(3));

  pkru.setAccessDisabled(3, false);
  pkru.setWriteDisabled(3, false);
  CHECK_EQ(pkru.raw(), 0U);

  // Out-of-range keys must be ignored rather than corrupting the register.
  pkru.setAccessDisabled(16, true);
  CHECK_EQ(pkru.raw(), 0U);
}

TEST_CASE(canonical_address_checks) {
  CHECK(isCanonical(0x00007FFFFFFFFFFFULL, false));
  CHECK(isCanonical(0xFFFF800000000000ULL, false));
  CHECK(!isCanonical(0x0000800000000000ULL, false)); // Hole in 4-level.

  // LA57 widens the canonical range by one bit.
  CHECK(isCanonical(0x00FFFFFFFFFFFFFFULL, true));
  CHECK(!isCanonical(0x0100000000000000ULL, true));
}
