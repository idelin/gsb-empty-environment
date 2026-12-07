#ifndef ODS_SCAN_HPP
#define ODS_SCAN_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ods_scan {

constexpr std::uint32_t kSectorSize = 512;
constexpr std::uint16_t kFileHeaderWords = 256;
constexpr std::uint16_t kFileHeaderChecksumWord = 255;

enum class Severity {
  warning,
  error,
};

enum class FindingCode {
  image_too_small,
  home_block_out_of_range,
  home_checksum1_mismatch,
  home_checksum2_mismatch,
  invalid_structure_level,
  invalid_cluster_factor,
  invalid_max_files,
  index_bitmap_out_of_range,
  index_bitmap_too_small,
  first_file_header_out_of_range,
  header_table_out_of_range,
  file_header_checksum_mismatch,
  header_offsets_non_monotonic,
  header_offset_out_of_bounds,
  invalid_map_size,
  fm2_truncated,
  fm2_invalid_format,
  fm2_zero_block_count,
  fm2_lbn_range_overflow,
  extension_fid_out_of_range,
  extension_header_out_of_range,
  extension_header_checksum_mismatch,
  extension_chain_cycle,
  active_file_header_invalid,
  storage_bitmap_unavailable,
  storage_bitmap_out_of_range,
  mapped_lbn_marked_free,
  lbn_alias,
  directory_record_unaligned,
  directory_record_out_of_bounds,
  directory_record_malformed,
  directory_cycle,
};

std::string to_string(Severity severity);
std::string to_string(FindingCode code);

struct Finding {
  FindingCode code = FindingCode::image_too_small;
  Severity severity = Severity::error;
  std::string message;
  std::uint64_t byte_offset = 0;
  std::uint32_t lbn = 0;
  std::uint32_t file_number = 0;
  std::uint32_t segment = 0;
};

struct HomeBlockInfo {
  bool present = false;
  bool checksum1_ok = false;
  bool checksum2_ok = false;
  std::uint32_t lbn = 0;
  std::uint8_t structure_version = 0;
  std::uint8_t structure_level = 0;
  std::uint16_t cluster_factor = 0;
  std::uint32_t max_files = 0;
  std::uint32_t index_bitmap_lbn = 0;
  std::uint16_t index_bitmap_blocks = 0;
  std::uint32_t first_file_header_lbn = 0;
};

// Format 0 occupies 1 16-bit word, format 1 two words, format 2 three words,
// and format 3 four words.  Values are stored little-endian on the raw media.
struct Fm2Pointer {
  std::uint8_t format = 0;
  std::uint8_t words = 0;
  std::uint32_t lbn = 0;
  std::uint32_t block_count = 0;
  bool sparse = false;
};

enum class Fm2DecodeStatus {
  ok,
  truncated,
  invalid_format,
};

struct Fm2DecodeResult {
  Fm2DecodeStatus status = Fm2DecodeStatus::truncated;
  Fm2Pointer pointer;
};

// Decodes one FM2 map pointer from bytes[offset, available).  The range end is
// the end of the current map area, so a pointer crossing that end is reported
// as truncated rather than read from the following header area.
Fm2DecodeResult decode_fm2(const std::uint8_t *bytes, std::size_t available,
                           std::size_t offset = 0);

struct Extent {
  std::uint32_t vbn = 0;
  std::uint32_t lbn = 0;
  std::uint32_t blocks = 1;
  std::uint8_t format = 0;
  std::uint32_t segment = 0;
  bool sparse = false;
};

struct FileInfo {
  std::uint32_t file_number = 0;
  std::uint16_t sequence = 0;
  std::uint16_t rvn = 0;
  std::uint32_t header_lbn = 0;
  std::uint16_t segment = 0;
  bool active = false;
  bool directory = false;
  bool header_checksum_ok = false;
  std::vector<Extent> extents;
};

struct ScanOptions {
  // The primary home block normally starts at LBN 1.
  std::uint32_t home_lbn = 1;
  // Zero means no user-imposed limit.  The scanner still refuses to walk
  // beyond the sectors present in the image.
  std::uint32_t max_file_headers = 0;
  bool check_storage_bitmap = true;
  bool check_directories = true;
};

struct ScanReport {
  bool volume_identified = false;
  std::uint64_t image_size = 0;
  std::uint32_t total_sectors = 0;
  HomeBlockInfo home;
  std::vector<FileInfo> files;
  std::vector<Finding> findings;

  bool has_errors() const;
};

class Scanner {
public:
  explicit Scanner(ScanOptions options = {}) : options_(options) {}

  ScanReport scan(const std::uint8_t *image, std::size_t size) const;

private:
  ScanOptions options_;
};

ScanReport scan_volume(const std::uint8_t *image, std::size_t size,
                       ScanOptions options = {});

} // namespace ods_scan

#endif // ODS_SCAN_HPP
