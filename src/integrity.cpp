#include "integrity/integrity.hpp"

#include <algorithm>
#include <cstring>

namespace integrity {
namespace {

constexpr uint32_t kJournalSectorMagic = 0x4A534354;  // "JSCT"
constexpr size_t kJournalHeaderSize = 16;
constexpr size_t kCommitIdOffset = kSectorSize - 8;

void put_le32(uint8_t* p, uint32_t v) {
  p[0] = static_cast<uint8_t>(v);
  p[1] = static_cast<uint8_t>(v >> 8);
  p[2] = static_cast<uint8_t>(v >> 16);
  p[3] = static_cast<uint8_t>(v >> 24);
}

void put_le64(uint8_t* p, uint64_t v) {
  for (int i = 0; i < 8; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}

uint32_t get_le32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) |
         (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t get_le64(const uint8_t* p) {
  uint64_t v = 0;
  for (int i = 0; i < 8; ++i) v |= static_cast<uint64_t>(p[i]) << (8 * i);
  return v;
}

uint32_t crc32_update(uint32_t crc, const uint8_t* data, size_t len) {
  crc = ~crc;
  for (size_t i = 0; i < len; ++i) {
    crc ^= data[i];
    for (int b = 0; b < 8; ++b)
      crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
  }
  return ~crc;
}

uint32_t crc32(const uint8_t* data, size_t len) {
  return crc32_update(0, data, len);
}

}  // namespace

std::array<uint8_t, kSectorSize> Superblock::encode() const {
  std::array<uint8_t, kSectorSize> buf{};
  std::memcpy(buf.data(), kSuperblockMagic.data(), kSuperblockMagic.size());
  put_le32(buf.data() + 8, version);
  put_le64(buf.data() + 12, provided_data_sectors);
  put_le32(buf.data() + 20, tag_size);
  put_le32(buf.data() + 24, journal_sections);
  put_le32(buf.data() + 28, sectors_per_section);
  put_le64(buf.data() + 32, recalc_sector);
  put_le32(buf.data() + 40, crc32(buf.data(), 40));
  return buf;
}

bool Superblock::decode(const uint8_t* data, size_t len, Superblock& out) {
  if (data == nullptr || len < 44) return false;
  if (std::memcmp(data, kSuperblockMagic.data(), kSuperblockMagic.size()) != 0)
    return false;
  if (crc32(data, 40) != get_le32(data + 40)) return false;
  Superblock sb;
  sb.version = get_le32(data + 8);
  sb.provided_data_sectors = get_le64(data + 12);
  sb.tag_size = get_le32(data + 20);
  sb.journal_sections = get_le32(data + 24);
  sb.sectors_per_section = get_le32(data + 28);
  sb.recalc_sector = get_le64(data + 32);
  if (sb.tag_size == 0 || sb.tag_size > kMaxTagSize) return false;
  if (sb.journal_sections == 0 || sb.sectors_per_section == 0) return false;
  out = sb;
  return true;
}

uint32_t entry_size(uint32_t tag_size) { return 8 + tag_size; }

uint32_t max_entries_per_sector(uint32_t tag_size) {
  const uint32_t es = entry_size(tag_size);
  if (es == 0) return 0;
  return static_cast<uint32_t>((kCommitIdOffset - kJournalHeaderSize) / es);
}

bool decode_journal_sector(const uint8_t* data, size_t len, uint32_t tag_size,
                           JournalSector& out) {
  if (data == nullptr || len < kSectorSize) return false;
  if (tag_size == 0 || tag_size > kMaxTagSize) return false;
  if (get_le32(data) != kJournalSectorMagic) return false;
  const uint32_t entry_count = get_le32(data + 8);
  if (entry_count > max_entries_per_sector(tag_size)) return false;
  const uint32_t es = entry_size(tag_size);
  uint32_t crc = crc32(data, 12);
  crc = crc32_update(crc, data + kJournalHeaderSize,
                     static_cast<size_t>(entry_count) * es);
  if (crc != get_le32(data + 12)) return false;

  JournalSector js;
  js.section_id = get_le32(data + 4);
  js.commit_id = get_le64(data + kCommitIdOffset);
  js.entries.reserve(entry_count);
  for (uint32_t i = 0; i < entry_count; ++i) {
    const uint8_t* e = data + kJournalHeaderSize + static_cast<size_t>(i) * es;
    JournalEntry entry;
    entry.logical_sector = get_le64(e);
    entry.tag.assign(e + 8, e + 8 + tag_size);
    js.entries.push_back(std::move(entry));
  }
  out = std::move(js);
  return true;
}

std::vector<uint8_t> encode_journal_sector(
    uint32_t section_id, uint64_t commit_id,
    const std::vector<JournalEntry>& entries, uint32_t tag_size) {
  std::vector<uint8_t> buf(kSectorSize, 0);
  if (tag_size == 0 || tag_size > kMaxTagSize) return buf;
  if (entries.size() > max_entries_per_sector(tag_size)) return buf;
  const uint32_t es = entry_size(tag_size);
  put_le32(buf.data(), kJournalSectorMagic);
  put_le32(buf.data() + 4, section_id);
  put_le32(buf.data() + 8, static_cast<uint32_t>(entries.size()));
  for (size_t i = 0; i < entries.size(); ++i) {
    uint8_t* e = buf.data() + kJournalHeaderSize + i * es;
    put_le64(e, entries[i].logical_sector);
    if (entries[i].tag.size() == tag_size)
      std::memcpy(e + 8, entries[i].tag.data(), tag_size);
  }
  uint32_t crc = crc32(buf.data(), 12);
  crc = crc32_update(crc, buf.data() + kJournalHeaderSize,
                     entries.size() * es);
  put_le32(buf.data() + 12, crc);
  put_le64(buf.data() + kCommitIdOffset, commit_id);
  return buf;
}

RecoverResult recover_journal(const std::vector<uint8_t>& image,
                              uint32_t journal_sections,
                              uint32_t sectors_per_section,
                              uint32_t tag_size) {
  RecoverResult result;
  result.sections_total = journal_sections;
  const size_t section_bytes =
      static_cast<size_t>(sectors_per_section) * kSectorSize;
  if (journal_sections == 0 || sectors_per_section == 0 || tag_size == 0 ||
      tag_size > kMaxTagSize ||
      image.size() != static_cast<size_t>(journal_sections) * section_bytes) {
    return result;
  }

  struct ValidSection {
    uint64_t commit_id;
    std::vector<JournalEntry> entries;
  };
  std::vector<ValidSection> valid;

  for (uint32_t s = 0; s < journal_sections; ++s) {
    const uint8_t* base = image.data() + static_cast<size_t>(s) * section_bytes;
    bool section_ok = true;
    uint64_t commit_id = 0;
    uint32_t section_id = 0;
    std::vector<JournalEntry> entries;
    for (uint32_t j = 0; j < sectors_per_section && section_ok; ++j) {
      JournalSector js;
      if (!decode_journal_sector(base + static_cast<size_t>(j) * kSectorSize,
                                 kSectorSize, tag_size, js)) {
        section_ok = false;  // header/checksum failure: drop whole section
        break;
      }
      if (j == 0) {
        commit_id = js.commit_id;
        section_id = js.section_id;
      } else if (js.section_id != section_id || js.commit_id != commit_id) {
        section_ok = false;  // torn write: inconsistent commit_ids
        break;
      }
      entries.insert(entries.end(),
                     std::make_move_iterator(js.entries.begin()),
                     std::make_move_iterator(js.entries.end()));
    }
    if (section_ok) {
      valid.push_back(ValidSection{commit_id, std::move(entries)});
    }
  }

  result.sections_committed = static_cast<uint32_t>(valid.size());
  result.sections_discarded = journal_sections - result.sections_committed;

  if (!valid.empty()) {
    std::sort(valid.begin(), valid.end(),
              [](const ValidSection& a, const ValidSection& b) {
                return a.commit_id < b.commit_id;
              });
    // Newest continuous commit chain: the run of consecutive commit_ids
    // ending at the maximum commit_id.
    size_t chain_begin = valid.size() - 1;
    while (chain_begin > 0 &&
           valid[chain_begin - 1].commit_id + 1 == valid[chain_begin].commit_id) {
      --chain_begin;
    }
    result.newest_commit_id = valid.back().commit_id;
    for (size_t i = chain_begin; i < valid.size(); ++i) {
      for (const JournalEntry& e : valid[i].entries)
        result.tags[e.logical_sector] = e.tag;  // newest commit wins
    }
  }

  result.ok = true;
  return result;
}

IntegrityEngine::IntegrityEngine(Superblock sb, TagCallback cb)
    : sb_(sb), cb_(std::move(cb)) {}

bool IntegrityEngine::load_journal_image(const std::vector<uint8_t>& image,
                                         RecoverResult* result) {
  RecoverResult r = recover_journal(image, sb_.journal_sections,
                                    sb_.sectors_per_section, sb_.tag_size);
  if (r.ok) {
    for (const auto& kv : r.tags) {
      tags_[kv.first] = kv.second;
      last_commit_[kv.first] = r.newest_commit_id;
    }
  }
  if (result != nullptr) *result = r;
  return r.ok;
}

IntegrityEngine::ReadError IntegrityEngine::read_sector(
    uint64_t sector, const uint8_t* data, size_t data_len, const uint8_t* tag,
    size_t tag_len) const {
  if (sector >= sb_.provided_data_sectors) return ReadError::kOutOfRange;
  if (data_len != kSectorSize || tag_len != sb_.tag_size)
    return ReadError::kLengthMismatch;
  std::array<uint8_t, kMaxTagSize> computed{};
  cb_(sector, data, data_len, computed.data());
  uint8_t diff = 0;
  for (uint32_t i = 0; i < sb_.tag_size; ++i) diff |= computed[i] ^ tag[i];
  return diff == 0 ? ReadError::kNone : ReadError::kTagMismatch;
}

bool IntegrityEngine::apply_committed_sector(uint64_t sector,
                                             uint64_t commit_id,
                                             const uint8_t* tag,
                                             size_t tag_len) {
  if (sector >= sb_.provided_data_sectors) return false;
  if (tag == nullptr || tag_len != sb_.tag_size) return false;
  const auto it = last_commit_.find(sector);
  if (it != last_commit_.end() && commit_id <= it->second) return false;
  last_commit_[sector] = commit_id;
  tags_[sector] = std::vector<uint8_t>(tag, tag + tag_len);
  return true;
}

const std::vector<uint8_t>* IntegrityEngine::recovered_tag(
    uint64_t sector) const {
  const auto it = tags_.find(sector);
  return it == tags_.end() ? nullptr : &it->second;
}

}  // namespace integrity
