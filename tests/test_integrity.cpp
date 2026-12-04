#include "integrity/integrity.hpp"

#include <cstdio>
#include <vector>

namespace {

int g_passed = 0;
int g_failed = 0;

#define CHECK(cond)                                                  \
  do {                                                               \
    if (cond) {                                                      \
      ++g_passed;                                                    \
    } else {                                                         \
      ++g_failed;                                                    \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__,   \
                   #cond);                                           \
    }                                                                \
  } while (0)

constexpr uint32_t kTagSize = 8;

// FNV-1a based tag callback used by the tests (stands in for HMAC/CMAC).
void test_tag_cb(uint64_t sector, const uint8_t* data, size_t len,
                 uint8_t* out) {
  uint64_t h = 1469598103934665603ULL;
  auto mix = [&h](uint8_t b) {
    h ^= b;
    h *= 1099511628211ULL;
  };
  for (int i = 0; i < 8; ++i) mix(static_cast<uint8_t>(sector >> (8 * i)));
  for (size_t i = 0; i < len; ++i) mix(data[i]);
  for (int i = 0; i < 8; ++i) out[i] = static_cast<uint8_t>(h >> (8 * i));
}

std::vector<uint8_t> make_tag(uint64_t sector, const uint8_t* data,
                              size_t len) {
  std::vector<uint8_t> tag(kTagSize);
  test_tag_cb(sector, data, len, tag.data());
  return tag;
}

integrity::Superblock make_superblock(uint32_t journal_sections,
                                      uint32_t sectors_per_section) {
  integrity::Superblock sb;
  sb.version = 1;
  sb.provided_data_sectors = 1024;
  sb.tag_size = kTagSize;
  sb.journal_sections = journal_sections;
  sb.sectors_per_section = sectors_per_section;
  sb.recalc_sector = 0;
  return sb;
}

integrity::JournalEntry make_entry(uint64_t logical_sector, uint8_t fill) {
  std::vector<uint8_t> data(integrity::kSectorSize, fill);
  integrity::JournalEntry e;
  e.logical_sector = logical_sector;
  e.tag = make_tag(logical_sector, data.data(), data.size());
  return e;
}

std::vector<uint8_t> make_section(uint32_t section_id, uint64_t commit_id,
                                  uint32_t sectors_per_section,
                                  const std::vector<integrity::JournalEntry>& entries) {
  std::vector<uint8_t> section;
  const uint32_t cap = integrity::max_entries_per_sector(kTagSize);
  size_t offset = 0;
  for (uint32_t j = 0; j < sectors_per_section; ++j) {
    std::vector<integrity::JournalEntry> chunk;
    for (uint32_t k = 0; k < cap && offset < entries.size(); ++k, ++offset)
      chunk.push_back(entries[offset]);
    auto sector = integrity::encode_journal_sector(section_id, commit_id, chunk,
                                                   kTagSize);
    section.insert(section.end(), sector.begin(), sector.end());
  }
  return section;
}

void test_superblock_roundtrip() {
  auto sb = make_superblock(4, 2);
  sb.recalc_sector = 12345;
  auto encoded = sb.encode();
  integrity::Superblock decoded;
  CHECK(integrity::Superblock::decode(encoded.data(), encoded.size(), decoded));
  CHECK(decoded.version == 1);
  CHECK(decoded.provided_data_sectors == 1024);
  CHECK(decoded.tag_size == kTagSize);
  CHECK(decoded.journal_sections == 4);
  CHECK(decoded.sectors_per_section == 2);
  CHECK(decoded.recalc_sector == 12345);
}

void test_superblock_rejects_corruption() {
  auto sb = make_superblock(4, 2);
  auto encoded = sb.encode();

  auto bad_magic = encoded;
  bad_magic[0] = 'X';
  integrity::Superblock out;
  CHECK(!integrity::Superblock::decode(bad_magic.data(), bad_magic.size(), out));

  auto bad_crc = encoded;
  bad_crc[20] ^= 0x01;  // flip one bit in tag_size
  CHECK(!integrity::Superblock::decode(bad_crc.data(), bad_crc.size(), out));

  CHECK(!integrity::Superblock::decode(encoded.data(), 10, out));  // truncated
}

void test_torn_write_section_discarded() {
  const uint32_t sps = 2;
  auto sb = make_superblock(2, sps);

  // Section 0: clean, commit_id 4.
  auto sec0 = make_section(0, 4, sps, {make_entry(10, 0xAA)});
  // Section 1: torn write - first sector committed as 5, second as 6.
  auto sec1 = make_section(1, 5, sps, {make_entry(20, 0xBB)});
  auto tail = integrity::encode_journal_sector(1, 6, {}, kTagSize);
  std::copy(tail.begin(), tail.end(), sec1.begin() + integrity::kSectorSize);

  std::vector<uint8_t> image;
  image.insert(image.end(), sec0.begin(), sec0.end());
  image.insert(image.end(), sec1.begin(), sec1.end());

  auto r = integrity::recover_journal(image, sb.journal_sections, sps, kTagSize);
  CHECK(r.ok);
  CHECK(r.sections_committed == 1);
  CHECK(r.sections_discarded == 1);
  CHECK(r.newest_commit_id == 4);
  CHECK(r.tags.count(10) == 1);
  CHECK(r.tags.count(20) == 0);  // torn section entries dropped
}

void test_corrupt_section_header_discarded() {
  const uint32_t sps = 1;
  auto sb = make_superblock(2, sps);

  auto sec0 = make_section(0, 7, sps, {make_entry(30, 0xCC)});
  auto sec1 = make_section(1, 8, sps, {make_entry(40, 0xDD)});
  sec1[12] ^= 0x80;  // corrupt header checksum field

  std::vector<uint8_t> image;
  image.insert(image.end(), sec0.begin(), sec0.end());
  image.insert(image.end(), sec1.begin(), sec1.end());

  auto r = integrity::recover_journal(image, sb.journal_sections, sps, kTagSize);
  CHECK(r.ok);
  CHECK(r.sections_committed == 1);
  CHECK(r.sections_discarded == 1);
  CHECK(r.tags.count(30) == 1);
  CHECK(r.tags.count(40) == 0);
}

void test_old_commit_replay_blocked() {
  const uint32_t sps = 1;
  auto sb = make_superblock(3, sps);

  // Sections 0+1 form the newest continuous chain (commit 9, 10).
  // Section 2 is a stale leftover with commit_id 7 from before a wrap.
  auto sec0 = make_section(0, 9, sps, {make_entry(50, 0x01)});
  auto sec1 = make_section(1, 10, sps, {make_entry(50, 0x02), make_entry(60, 0x03)});
  auto sec2 = make_section(2, 7, sps, {make_entry(50, 0xEE), make_entry(70, 0xEF)});

  std::vector<uint8_t> image;
  image.insert(image.end(), sec0.begin(), sec0.end());
  image.insert(image.end(), sec1.begin(), sec1.end());
  image.insert(image.end(), sec2.begin(), sec2.end());

  auto r = integrity::recover_journal(image, sb.journal_sections, sps, kTagSize);
  CHECK(r.ok);
  CHECK(r.sections_committed == 3);
  CHECK(r.newest_commit_id == 10);

  // Sector 50 must carry the tag from commit 10, not the stale commit 7 one.
  auto expected = make_entry(50, 0x02).tag;
  auto stale = make_entry(50, 0xEE).tag;
  CHECK(r.tags.count(50) == 1);
  CHECK(r.tags[50] == expected);
  CHECK(r.tags[50] != stale);
  CHECK(r.tags.count(60) == 1);
  // Sector 70 exists only in the stale section: must not be resurrected.
  CHECK(r.tags.count(70) == 0);
}

void test_online_tag_verification() {
  auto sb = make_superblock(2, 1);
  integrity::IntegrityEngine engine(sb, test_tag_cb);

  std::vector<uint8_t> data(integrity::kSectorSize, 0x5A);
  auto tag = make_tag(3, data.data(), data.size());

  CHECK(engine.read_sector(3, data.data(), data.size(), tag.data(),
                           tag.size()) == integrity::IntegrityEngine::ReadError::kNone);

  // Single-bit tamper in the data payload.
  auto tampered = data;
  tampered[100] ^= 0x01;
  CHECK(engine.read_sector(3, tampered.data(), tampered.size(), tag.data(),
                           tag.size()) == integrity::IntegrityEngine::ReadError::kTagMismatch);

  // Single-bit tamper in the tag itself.
  auto bad_tag = tag;
  bad_tag[2] ^= 0x01;
  CHECK(engine.read_sector(3, data.data(), data.size(), bad_tag.data(),
                           bad_tag.size()) == integrity::IntegrityEngine::ReadError::kTagMismatch);

  // Length mismatches.
  CHECK(engine.read_sector(3, data.data(), data.size() - 1, tag.data(),
                           tag.size()) == integrity::IntegrityEngine::ReadError::kLengthMismatch);
  CHECK(engine.read_sector(3, data.data(), data.size(), tag.data(),
                           tag.size() - 1) == integrity::IntegrityEngine::ReadError::kLengthMismatch);

  // Out-of-range sector numbers.
  CHECK(engine.read_sector(sb.provided_data_sectors, data.data(), data.size(),
                           tag.data(), tag.size()) == integrity::IntegrityEngine::ReadError::kOutOfRange);
  CHECK(engine.read_sector(~0ULL, data.data(), data.size(), tag.data(),
                           tag.size()) == integrity::IntegrityEngine::ReadError::kOutOfRange);
}

void test_rollback_commit_rejected() {
  auto sb = make_superblock(2, 1);
  integrity::IntegrityEngine engine(sb, test_tag_cb);

  auto tag_v1 = make_entry(9, 0x11).tag;
  auto tag_v2 = make_entry(9, 0x22).tag;

  CHECK(engine.apply_committed_sector(9, 100, tag_v2.data(), tag_v2.size()));
  // Older or equal commit_ids must be rejected (anti-rollback).
  CHECK(!engine.apply_committed_sector(9, 99, tag_v1.data(), tag_v1.size()));
  CHECK(!engine.apply_committed_sector(9, 100, tag_v1.data(), tag_v1.size()));
  const auto* stored = engine.recovered_tag(9);
  CHECK(stored != nullptr && *stored == tag_v2);
  // A newer commit_id is accepted.
  CHECK(engine.apply_committed_sector(9, 101, tag_v1.data(), tag_v1.size()));
  stored = engine.recovered_tag(9);
  CHECK(stored != nullptr && *stored == tag_v1);
  // Out-of-range sector and bad tag length are rejected.
  CHECK(!engine.apply_committed_sector(sb.provided_data_sectors, 102,
                                       tag_v1.data(), tag_v1.size()));
  CHECK(!engine.apply_committed_sector(9, 102, tag_v1.data(), tag_v1.size() - 1));
}

void test_engine_load_journal() {
  auto sb = make_superblock(2, 1);
  integrity::IntegrityEngine engine(sb, test_tag_cb);

  auto sec0 = make_section(0, 20, 1, {make_entry(5, 0x77)});
  auto sec1 = make_section(1, 21, 1, {make_entry(6, 0x88)});
  std::vector<uint8_t> image;
  image.insert(image.end(), sec0.begin(), sec0.end());
  image.insert(image.end(), sec1.begin(), sec1.end());

  integrity::RecoverResult r;
  CHECK(engine.load_journal_image(image, &r));
  CHECK(r.newest_commit_id == 21);
  const auto* t5 = engine.recovered_tag(5);
  CHECK(t5 != nullptr && *t5 == make_entry(5, 0x77).tag);
  const auto* t6 = engine.recovered_tag(6);
  CHECK(t6 != nullptr && *t6 == make_entry(6, 0x88).tag);
  CHECK(engine.recovered_tag(7) == nullptr);

  // Recovered sectors are anchored at the newest commit: older replays fail.
  auto stale = make_entry(5, 0x99).tag;
  CHECK(!engine.apply_committed_sector(5, 20, stale.data(), stale.size()));
  CHECK(engine.apply_committed_sector(5, 22, stale.data(), stale.size()));
}

}  // namespace

int main() {
  test_superblock_roundtrip();
  test_superblock_rejects_corruption();
  test_torn_write_section_discarded();
  test_corrupt_section_header_discarded();
  test_old_commit_replay_blocked();
  test_online_tag_verification();
  test_rollback_commit_rejected();
  test_engine_load_journal();

  std::fprintf(stderr, "%d passed, %d failed\n", g_passed, g_failed);
  return g_failed == 0 ? 0 : 1;
}
