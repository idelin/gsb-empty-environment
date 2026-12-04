#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <vector>

namespace integrity {

constexpr uint32_t kSectorSize = 512;
constexpr uint32_t kMaxTagSize = 64;
constexpr std::array<char, 8> kSuperblockMagic = {'i', 'n', 't', 'e',
                                                  'g', 'r', 't', '\0'};

// dm-integrity style superblock stored in sector 0.
struct Superblock {
  uint32_t version = 1;
  uint64_t provided_data_sectors = 0;
  uint32_t tag_size = 0;
  uint32_t journal_sections = 0;
  uint64_t recalc_sector = 0;
  uint32_t sectors_per_section = 0;

  std::array<uint8_t, kSectorSize> encode() const;
  static bool decode(const uint8_t* data, size_t len, Superblock& out);
};

struct JournalEntry {
  uint64_t logical_sector = 0;
  std::vector<uint8_t> tag;
};

struct JournalSector {
  uint32_t section_id = 0;
  uint64_t commit_id = 0;
  std::vector<JournalEntry> entries;
};

uint32_t entry_size(uint32_t tag_size);
uint32_t max_entries_per_sector(uint32_t tag_size);

bool decode_journal_sector(const uint8_t* data, size_t len, uint32_t tag_size,
                           JournalSector& out);
std::vector<uint8_t> encode_journal_sector(
    uint32_t section_id, uint64_t commit_id,
    const std::vector<JournalEntry>& entries, uint32_t tag_size);

struct RecoverResult {
  bool ok = false;
  uint64_t newest_commit_id = 0;
  uint32_t sections_total = 0;
  uint32_t sections_committed = 0;
  uint32_t sections_discarded = 0;
  std::map<uint64_t, std::vector<uint8_t>> tags;
};

// Scans every journal section, drops torn/corrupt sections, then replays only
// the newest continuous commit chain. Older commit_id leftovers are ignored.
RecoverResult recover_journal(const std::vector<uint8_t>& image,
                              uint32_t journal_sections,
                              uint32_t sectors_per_section,
                              uint32_t tag_size);

class IntegrityEngine {
 public:
  enum class ReadError { kNone, kOutOfRange, kLengthMismatch, kTagMismatch };

  // Computes the tag for a data sector into `out` (tag_size bytes).
  using TagCallback =
      std::function<void(uint64_t sector, const uint8_t* data, size_t len,
                         uint8_t* out)>;

  IntegrityEngine(Superblock sb, TagCallback cb);

  bool load_journal_image(const std::vector<uint8_t>& image,
                          RecoverResult* result = nullptr);

  ReadError read_sector(uint64_t sector, const uint8_t* data, size_t data_len,
                        const uint8_t* tag, size_t tag_len) const;

  // Applies a committed tag update. Rejects non-increasing commit_ids for the
  // same logical sector to block historical tag rollback replays.
  bool apply_committed_sector(uint64_t sector, uint64_t commit_id,
                              const uint8_t* tag, size_t tag_len);

  const std::vector<uint8_t>* recovered_tag(uint64_t sector) const;
  const Superblock& superblock() const { return sb_; }

 private:
  Superblock sb_;
  TagCallback cb_;
  std::map<uint64_t, std::vector<uint8_t>> tags_;
  std::map<uint64_t, uint64_t> last_commit_;
};

}  // namespace integrity
