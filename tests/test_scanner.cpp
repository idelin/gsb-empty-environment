#include <cstring>

#include "mpk_audit/mpk_audit.hpp"
#include "test_framework.hpp"

using namespace mpk_audit;

TEST_CASE(detect_plain_wrpkru) {
  const u8 code[] = {0x90, 0x0F, 0x01, 0xEF, 0xC3};
  const auto hits = scanBuffer(code, sizeof(code), 0x1000ULL);
  CHECK_EQ(hits.size(), 1U);
  CHECK_EQ(hits[0].type, SensitiveOpType::kWrpkru);
  CHECK_EQ(hits[0].core_address, 0x1001ULL);
  CHECK_EQ(hits[0].virtual_address, 0x1001ULL);
  CHECK_EQ(hits[0].length, 3U);
  CHECK(!hits[0].inside_gate);
}

TEST_CASE(wrpkru_hidden_in_immediate_bytes) {
  // A benign-looking move whose immediate/offset embeds 0F 01 EF.
  const u8 code[] = {0x48, 0xC7, 0xC0, 0x0F, 0x01, 0xEF, 0x00};
  const auto hits = scanBuffer(code, sizeof(code), 0x2000ULL);
  CHECK_EQ(hits.size(), 1U);
  CHECK_EQ(hits[0].core_address, 0x2003ULL);
}

TEST_CASE(wrpkru_with_rex_and_legacy_prefixes) {
  // 66 64 41 0F 01 EF: operand/segment/REX.B prefixes before WRPKRU.
  const u8 code[] = {0x66, 0x64, 0x41, 0x0F, 0x01, 0xEF};
  const auto hits = scanBuffer(code, sizeof(code), 0x3000ULL);
  CHECK_EQ(hits.size(), 1U);
  CHECK_EQ(hits[0].type, SensitiveOpType::kWrpkru);
  CHECK_EQ(hits[0].virtual_address, 0x3000ULL);
  CHECK_EQ(hits[0].core_address, 0x3003ULL);
  CHECK_EQ(hits[0].prefix_length, 3U);
  CHECK_EQ(hits[0].length, 6U);
}

TEST_CASE(overlapping_sequences_all_reported) {
  // Two WRPKRU cores, the second embedded starting inside the first. At
  // offset 0 the chain decodes 0F 01 EF; offset 4 yields another 0F 01 EF
  // whose prefix byte is the preceding 0x90, proving every offset is tried.
  const u8 code[] = {0x0F, 0x01, 0xEF, 0x90, 0x0F, 0x01, 0xEF};
  const auto hits = scanBuffer(code, sizeof(code), 0x4000ULL);
  CHECK_EQ(hits.size(), 2U);
  CHECK_EQ(hits[0].core_address, 0x4000ULL);
  CHECK_EQ(hits[1].core_address, 0x4004ULL);
}

TEST_CASE(detect_xrstor_rex_variants) {
  // 0F AE /5: ModRM 0x28 (mod=0, reg=5, rm=0), and a REX.W variant 0x48.
  const u8 plain[] = {0x0F, 0xAE, 0x28};
  auto hits = scanBuffer(plain, sizeof(plain), 0x5000ULL);
  CHECK_EQ(hits.size(), 1U);
  CHECK_EQ(hits[0].type, SensitiveOpType::kXrstor);

  const u8 rex[] = {0x48, 0x0F, 0xAE, 0x2F}; // reg=5, rm=7.
  hits = scanBuffer(rex, sizeof(rex), 0x5100ULL);
  CHECK_EQ(hits.size(), 1U);
  CHECK_EQ(hits[0].type, SensitiveOpType::kXrstor);
  CHECK_EQ(hits[0].prefix_length, 1U);

  // A different reg field (e.g. /0) must not be treated as XRSTOR.
  const u8 other[] = {0x0F, 0xAE, 0x00};
  hits = scanBuffer(other, sizeof(other), 0x5200ULL);
  CHECK_EQ(hits.size(), 0U);
}

TEST_CASE(detect_xrstors) {
  // 0F C7 /3: ModRM 0x1E has reg=3.
  const u8 code[] = {0xF3, 0x0F, 0xC7, 0x1E};
  const auto hits = scanBuffer(code, sizeof(code), 0x6000ULL);
  CHECK_EQ(hits.size(), 1U);
  CHECK_EQ(hits[0].type, SensitiveOpType::kXrstors);
  CHECK_EQ(hits[0].prefix_length, 1U);

  const u8 wrong[] = {0x0F, 0xC7, 0x10}; // reg=0 -> not XRSTORS.
  const auto none = scanBuffer(wrong, sizeof(wrong), 0x6100ULL);
  CHECK_EQ(none.size(), 0U);
}

TEST_CASE(gate_whitelist_marks_inside_gate) {
  const u8 code[] = {0x0F, 0x01, 0xEF};
  const std::vector<AddressRange> gates = {
      AddressRange{0x7000ULL, 0x7100ULL}};
  const auto hits = scanBuffer(code, sizeof(code), 0x7000ULL, gates);
  CHECK_EQ(hits.size(), 1U);
  CHECK(hits[0].inside_gate);

  const auto outside = scanBuffer(code, sizeof(code), 0x8000ULL, gates);
  CHECK(!outside[0].inside_gate);
}

TEST_CASE(cross_page_wrpkru_split_detected) {
  // Place 0F 01 EF across a 4 KiB boundary: 0F at last byte, rest next page.
  SparsePhysicalMemory memory;
  PageTableBuilder builder(memory, false);
  const u64 page_a = 0x00000000700000ULL;
  const u64 page_b = page_a + kPageSize;
  builder.map4k(page_a,
                makePteFlags(true, true, true, false, 2, false));
  builder.map4k(page_b,
                makePteFlags(true, true, true, false, 2, false));

  const Translation ta = translate(memory,
                                   WalkConfig{false, builder.cr3()}, page_a);
  const Translation tb = translate(memory,
                                   WalkConfig{false, builder.cr3()}, page_b);
  memory.writeByte(ta.physical_address + (kPageSize - 1U), 0x0F);
  memory.writeByte(tb.physical_address, 0x01);
  memory.writeByte(tb.physical_address + 1U, 0xEF);

  SparseVirtualByteSource source(memory, memory,
                                 WalkConfig{false, builder.cr3()});
  const u64 start = page_a + kPageSize - 2U;
  const auto hits = scanVirtual(source, start, page_b + 4U);
  CHECK_EQ(hits.size(), 1U);
  CHECK_EQ(hits[0].type, SensitiveOpType::kWrpkru);
  CHECK_EQ(hits[0].core_address, page_a + kPageSize - 1U);
  CHECK_EQ(hits[0].length, 3U);
}

TEST_CASE(scan_ignores_unmapped_gap_without_false_match) {
  SparsePhysicalMemory memory;
  PageTableBuilder builder(memory, false);
  const u64 page_a = 0x00000000900000ULL;
  builder.map4k(page_a,
                makePteFlags(true, true, true, false, 2, false));
  const Translation ta = translate(memory,
                                   WalkConfig{false, builder.cr3()}, page_a);
  memory.writeByte(ta.physical_address, 0x0F);

  SparseVirtualByteSource source(memory, memory,
                                 WalkConfig{false, builder.cr3()});
  // Next page is unmapped; no three contiguous sensitive bytes can form.
  const auto hits = scanVirtual(source, page_a, page_a + 2 * kPageSize);
  CHECK_EQ(hits.size(), 0U);
}
