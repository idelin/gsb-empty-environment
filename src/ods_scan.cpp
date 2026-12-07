#include "ods_scan.hpp"

#include <algorithm>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace ods_scan {
namespace {

constexpr std::uint32_t kMaxReasonableHeaders = 1u << 20;

std::uint16_t read_u16(const std::uint8_t *data) {
  return static_cast<std::uint16_t>(data[0]) |
         static_cast<std::uint16_t>(static_cast<std::uint16_t>(data[1]) << 8);
}

std::uint32_t read_u32(const std::uint8_t *data) {
  return static_cast<std::uint32_t>(data[0]) |
         (static_cast<std::uint32_t>(data[1]) << 8) |
         (static_cast<std::uint32_t>(data[2]) << 16) |
         (static_cast<std::uint32_t>(data[3]) << 24);
}

std::uint16_t additive_sum(const std::uint8_t *data, std::size_t words) {
  std::uint32_t sum = 0;
  for (std::size_t i = 0; i < words; ++i) {
    sum += read_u16(data + i * 2);
    sum &= 0xFFFFu;
  }
  return static_cast<std::uint16_t>(sum);
}

bool sector_range_ok(std::uint32_t lbn, std::uint32_t blocks,
                     std::uint32_t total_sectors) {
  if (blocks == 0) {
    return true;
  }
  return static_cast<std::uint64_t>(lbn) + blocks <= total_sectors;
}

const std::uint8_t *sector_ptr(const std::uint8_t *image, std::size_t size,
                               std::uint32_t lbn) {
  if (lbn > size / kSectorSize) {
    return nullptr;
  }
  const std::uint64_t offset = static_cast<std::uint64_t>(lbn) * kSectorSize;
  if (offset > size || size - offset < kSectorSize) {
    return nullptr;
  }
  return image + offset;
}

void add_finding(ScanReport &report, FindingCode code, Severity severity,
                 const std::string &message, std::uint64_t byte_offset,
                 std::uint32_t lbn = 0, std::uint32_t file_number = 0,
                 std::uint32_t segment = 0) {
  Finding finding;
  finding.code = code;
  finding.severity = severity;
  finding.message = message;
  finding.byte_offset = byte_offset;
  finding.lbn = lbn;
  finding.file_number = file_number;
  finding.segment = segment;
  report.findings.push_back(std::move(finding));
}

struct HomeFields {
  std::uint32_t homelbn = 0;
  std::uint32_t alhomelbn = 0;
  std::uint32_t altidxlbn = 0;
  std::uint8_t structure_version = 0;
  std::uint8_t structure_level = 0;
  std::uint16_t cluster = 0;
  std::uint16_t homevbn = 0;
  std::uint16_t alhomevbn = 0;
  std::uint16_t altidxvbn = 0;
  std::uint16_t ibmapvbn = 0;
  std::uint32_t ibmaplbn = 0;
  std::uint32_t maxfiles = 0;
  std::uint16_t ibmapsize = 0;
  std::uint16_t checksum1 = 0;
  std::uint16_t checksum2 = 0;
};

HomeFields parse_home(const std::uint8_t *block) {
  HomeFields result;
  result.homelbn = read_u32(block + 0);
  result.alhomelbn = read_u32(block + 4);
  result.altidxlbn = read_u32(block + 8);
  result.structure_version = block[12];
  result.structure_level = block[13];
  result.cluster = read_u16(block + 14);
  result.homevbn = read_u16(block + 16);
  result.alhomevbn = read_u16(block + 18);
  result.altidxvbn = read_u16(block + 20);
  result.ibmapvbn = read_u16(block + 22);
  result.ibmaplbn = read_u32(block + 24);
  result.maxfiles = read_u32(block + 28);
  result.ibmapsize = read_u16(block + 32);
  result.checksum1 = read_u16(block + 58);
  result.checksum2 = read_u16(block + 510);
  return result;
}

struct HeaderFields {
  std::uint8_t idoffset = 0;
  std::uint8_t mpoffset = 0;
  std::uint8_t acoffset = 0;
  std::uint8_t rsoffset = 0;
  std::uint16_t segment = 0;
  std::uint16_t structure_level = 0;
  std::uint16_t fid_number = 0;
  std::uint16_t fid_sequence = 0;
  std::uint16_t fid_rvn = 0;
  std::uint16_t ext_number = 0;
  std::uint16_t ext_sequence = 0;
  std::uint16_t ext_rvn = 0;
  std::uint32_t filechar = 0;
  std::uint8_t map_inuse = 0;
  bool checksum_ok = false;
};

HeaderFields parse_header(const std::uint8_t *block) {
  HeaderFields result;
  result.idoffset = block[0];
  result.mpoffset = block[1];
  result.acoffset = block[2];
  result.rsoffset = block[3];
  result.segment = read_u16(block + 4);
  result.structure_level = read_u16(block + 6);
  result.fid_number = read_u16(block + 8);
  result.fid_sequence = read_u16(block + 10);
  result.fid_rvn = read_u16(block + 12);
  result.ext_number = read_u16(block + 14);
  result.ext_sequence = read_u16(block + 16);
  result.ext_rvn = read_u16(block + 18);
  result.filechar = read_u32(block + 52);
  result.map_inuse = block[58];
  result.checksum_ok = additive_sum(block, kFileHeaderChecksumWord) ==
                       read_u16(block + kFileHeaderChecksumWord * 2);
  return result;
}

bool validate_header_offsets(const HeaderFields &header, ScanReport &report,
                             std::uint32_t file_number, std::uint32_t segment,
                             std::uint64_t header_offset) {
  bool ok = true;
  if (header.idoffset > header.mpoffset || header.mpoffset > header.acoffset ||
      header.acoffset > header.rsoffset) {
    ok = false;
    add_finding(report, FindingCode::header_offsets_non_monotonic,
                Severity::error,
                "ident/map/ACL/reserved offsets are not monotonically "
                "increasing",
                header_offset, 0, file_number, segment);
  }

  const std::uint16_t map_words =
      static_cast<std::uint16_t>(header.acoffset - header.mpoffset);
  if (header.map_inuse > map_words) {
    ok = false;
    add_finding(report, FindingCode::invalid_map_size, Severity::error,
                "map-in-use word count exceeds the map area", header_offset, 0,
                file_number, segment);
  }
  return ok;
}

bool index_bitmap_bit(const std::vector<std::uint8_t> &bitmap,
                      std::uint32_t file_number) {
  if (file_number == 0) {
    return false;
  }
  const std::uint64_t bit = static_cast<std::uint64_t>(file_number - 1);
  const std::uint64_t byte_index = bit / 8;
  if (byte_index >= bitmap.size()) {
    return false;
  }
  return ((bitmap[static_cast<std::size_t>(byte_index)] >> (bit & 7u)) & 1u) !=
         0;
}

struct StorageBitmapView {
  bool available = false;
  std::uint32_t total_sectors = 0;
  const std::uint8_t *image = nullptr;
  std::size_t image_size = 0;
  std::vector<std::uint32_t> block_lbns;

  bool is_free(std::uint32_t lbn, bool &readable) const {
    readable = false;
    if (!available || lbn >= total_sectors) {
      return false;
    }
    const std::uint32_t block_index = lbn / 4096u;
    if (block_index >= block_lbns.size()) {
      return false;
    }
    const std::uint8_t *block =
        sector_ptr(image, image_size, block_lbns[block_index]);
    if (block == nullptr) {
      return false;
    }
    const std::uint32_t bit = lbn & 4095u;
    readable = true;
    return ((block[bit / 8] >> (bit & 7u)) & 1u) != 0;
  }
};

bool resolve_vbn(const std::vector<Extent> &extents, std::uint32_t vbn,
                 std::uint32_t &lbn) {
  for (const Extent &extent : extents) {
    if (extent.sparse) {
      continue;
    }
    if (vbn >= extent.vbn && vbn - extent.vbn < extent.blocks) {
      lbn = extent.lbn + (vbn - extent.vbn);
      return true;
    }
  }
  return false;
}

StorageBitmapView build_storage_bitmap(const std::uint8_t *image,
                                       std::size_t size, ScanReport &report,
                                       const FileInfo *bitmap_file) {
  StorageBitmapView view;
  view.total_sectors = report.total_sectors;
  view.image = image;
  view.image_size = size;

  if (bitmap_file == nullptr) {
    add_finding(report, FindingCode::storage_bitmap_unavailable,
                Severity::warning,
                "BITMAP.SYS (file 4) is unavailable; free-block checks "
                "were skipped",
                0);
    return view;
  }

  const std::uint32_t needed_blocks = (report.total_sectors + 4095u) / 4096u;
  view.block_lbns.reserve(needed_blocks);
  for (std::uint32_t block_index = 0; block_index < needed_blocks;
       ++block_index) {
    std::uint32_t lbn = 0;
    const std::uint32_t vbn = block_index + 2;
    if (!resolve_vbn(bitmap_file->extents, vbn, lbn)) {
      add_finding(
          report, FindingCode::storage_bitmap_unavailable, Severity::warning,
          "BITMAP.SYS mapping does not cover all allocation "
          "bitmap virtual blocks",
          static_cast<std::uint64_t>(bitmap_file->header_lbn) * kSectorSize,
          lbn, bitmap_file->file_number, 0);
      return view;
    }
    if (!sector_range_ok(lbn, 1, report.total_sectors)) {
      add_finding(report, FindingCode::storage_bitmap_out_of_range,
                  Severity::error,
                  "BITMAP.SYS allocation bitmap block is outside the "
                  "image",
                  static_cast<std::uint64_t>(lbn) * kSectorSize, lbn,
                  bitmap_file->file_number, 0);
      return view;
    }
    view.block_lbns.push_back(lbn);
  }
  view.available = true;
  return view;
}

struct DirectoryEdge {
  std::uint32_t from = 0;
  std::uint32_t to = 0;
  std::uint64_t byte_offset = 0;
  std::uint32_t lbn = 0;
};

void parse_directory_block(const std::uint8_t *block, std::uint32_t lbn,
                           const FileInfo &owner,
                           const std::unordered_set<std::uint32_t> &directories,
                           ScanReport &report,
                           std::vector<DirectoryEdge> &edges) {
  std::size_t position = 0;
  while (position < kSectorSize) {
    if (position + 2 > kSectorSize) {
      add_finding(report, FindingCode::directory_record_out_of_bounds,
                  Severity::error,
                  "directory record header crosses the block boundary",
                  static_cast<std::uint64_t>(lbn) * kSectorSize + position, lbn,
                  owner.file_number, 0);
      break;
    }
    const std::uint16_t record_size = read_u16(block + position);
    if (record_size == 0) {
      break;
    }

    const std::uint64_t record_offset =
        static_cast<std::uint64_t>(lbn) * kSectorSize + position;

    if ((record_size & 1u) != 0) {
      add_finding(report, FindingCode::directory_record_unaligned,
                  Severity::error,
                  "directory record length is not even-aligned", record_offset,
                  lbn, owner.file_number, 0);
    }

    if (record_size < 6 ||
        static_cast<std::uint32_t>(position) + record_size > kSectorSize) {
      add_finding(report, FindingCode::directory_record_out_of_bounds,
                  Severity::error,
                  "directory record extends beyond its 512-byte block",
                  record_offset, lbn, owner.file_number, 0);
      break;
    }

    const std::uint8_t name_count = block[position + 5];
    const std::uint32_t version_bytes =
        static_cast<std::uint32_t>(name_count) * 8u;
    if (record_size < 6u + version_bytes) {
      add_finding(report, FindingCode::directory_record_malformed,
                  Severity::error,
                  "directory record is too short for its version entries",
                  record_offset, lbn, owner.file_number, 0);
      position += record_size;
      continue;
    }

    const std::uint32_t name_bytes = record_size - 6u - version_bytes;
    for (std::uint32_t i = 0; i < name_count; ++i) {
      const std::size_t version_offset = position + 6 + name_bytes + i * 8;
      const std::uint32_t child_number = read_u16(block + version_offset + 2);
      if (child_number != 0 && directories.count(child_number) != 0) {
        edges.push_back(DirectoryEdge{
            owner.file_number, child_number,
            static_cast<std::uint64_t>(lbn) * kSectorSize + version_offset,
            lbn});
      }
    }

    position += record_size;
  }
}

void detect_directory_cycles(const std::vector<DirectoryEdge> &edges,
                             ScanReport &report) {
  std::unordered_map<std::uint32_t, std::vector<std::size_t>> adjacency;
  for (std::size_t i = 0; i < edges.size(); ++i) {
    adjacency[edges[i].from].push_back(i);
  }

  std::unordered_map<std::uint32_t, std::uint8_t> state;
  for (const auto &entry : adjacency) {
    if (state.count(entry.first) != 0) {
      continue;
    }

    std::vector<std::pair<std::uint32_t, std::size_t>> stack;
    state[entry.first] = 1;
    stack.emplace_back(entry.first, 0);
    while (!stack.empty()) {
      std::uint32_t node = stack.back().first;
      std::size_t &next_edge = stack.back().second;
      const std::vector<std::size_t> &outgoing = adjacency[node];
      if (next_edge >= outgoing.size()) {
        state[node] = 2;
        stack.pop_back();
        continue;
      }

      const DirectoryEdge &edge = edges[outgoing[next_edge++]];
      const auto found = state.find(edge.to);
      if (found != state.end() && found->second == 1) {
        add_finding(report, FindingCode::directory_cycle, Severity::error,
                    "directory graph contains a cycle", edge.byte_offset,
                    edge.lbn, edge.from, 0);
        continue;
      }
      if (found == state.end()) {
        state[edge.to] = 1;
        stack.emplace_back(edge.to, 0);
      }
    }
  }
}

void scan_directories(const std::uint8_t *image, std::size_t size,
                      const std::vector<FileInfo> &files, ScanReport &report) {
  std::unordered_set<std::uint32_t> directories;
  for (const FileInfo &file : files) {
    if (file.directory) {
      directories.insert(file.file_number);
    }
  }

  std::vector<DirectoryEdge> edges;
  for (const FileInfo &file : files) {
    if (!file.directory) {
      continue;
    }
    for (const Extent &extent : file.extents) {
      if (extent.sparse) {
        continue;
      }
      for (std::uint32_t i = 0; i < extent.blocks; ++i) {
        const std::uint64_t lbn64 = static_cast<std::uint64_t>(extent.lbn) + i;
        if (lbn64 >= report.total_sectors) {
          break;
        }
        const std::uint32_t lbn = static_cast<std::uint32_t>(lbn64);
        const std::uint8_t *block = sector_ptr(image, size, lbn);
        if (block == nullptr) {
          continue;
        }
        parse_directory_block(block, lbn, file, directories, report, edges);
      }
    }
  }

  detect_directory_cycles(edges, report);
}

bool directory_flag(std::uint32_t filechar) {
  constexpr std::uint32_t kDirectoryBit = 1u << 13;
  return (filechar & kDirectoryBit) != 0;
}

} // namespace

Fm2DecodeResult decode_fm2(const std::uint8_t *bytes, std::size_t available,
                           std::size_t offset) {
  Fm2DecodeResult result;
  if (bytes == nullptr || offset >= available || available - offset < 2) {
    result.status = Fm2DecodeStatus::truncated;
    return result;
  }

  const std::uint16_t word0 = read_u16(bytes + offset);
  const std::uint8_t format = static_cast<std::uint8_t>(word0 >> 14);
  const std::uint8_t words = static_cast<std::uint8_t>(format + 1);
  if (format > 3) {
    result.status = Fm2DecodeStatus::invalid_format;
    return result;
  }

  const std::size_t needed = static_cast<std::size_t>(words) * 2;
  if (needed > available - offset) {
    result.status = Fm2DecodeStatus::truncated;
    result.pointer.format = format;
    result.pointer.words = words;
    return result;
  }

  result.status = Fm2DecodeStatus::ok;
  result.pointer.format = format;
  result.pointer.words = words;

  switch (format) {
  case 0:
    // One-word placement/compact form: a 14-bit inline LBN representing
    // a single block.  A zero word is the natural map-area terminator.
    result.pointer.lbn = word0 & 0x3FFFu;
    result.pointer.block_count = 1;
    break;
  case 1:
    result.pointer.block_count = word0 & 0x00FFu;
    result.pointer.lbn =
        (static_cast<std::uint32_t>((word0 >> 8) & 0x003Fu) << 16) |
        read_u16(bytes + offset + 2);
    break;
  case 2:
    result.pointer.block_count = word0 & 0x3FFFu;
    result.pointer.lbn =
        read_u16(bytes + offset + 2) |
        (static_cast<std::uint32_t>(read_u16(bytes + offset + 4)) << 16);
    break;
  case 3:
    result.pointer.block_count = read_u16(bytes + offset + 2);
    result.pointer.lbn =
        read_u16(bytes + offset + 4) |
        (static_cast<std::uint32_t>(read_u16(bytes + offset + 6)) << 16);
    break;
  default:
    result.status = Fm2DecodeStatus::invalid_format;
    break;
  }

  result.pointer.sparse =
      result.pointer.lbn == 0xFFFFFFFFu && result.pointer.block_count != 0;
  return result;
}

std::string to_string(Severity severity) {
  switch (severity) {
  case Severity::warning:
    return "warning";
  case Severity::error:
    return "error";
  }
  return "error";
}

std::string to_string(FindingCode code) {
  switch (code) {
  case FindingCode::image_too_small:
    return "image_too_small";
  case FindingCode::home_block_out_of_range:
    return "home_block_out_of_range";
  case FindingCode::home_checksum1_mismatch:
    return "home_checksum1_mismatch";
  case FindingCode::home_checksum2_mismatch:
    return "home_checksum2_mismatch";
  case FindingCode::invalid_structure_level:
    return "invalid_structure_level";
  case FindingCode::invalid_cluster_factor:
    return "invalid_cluster_factor";
  case FindingCode::invalid_max_files:
    return "invalid_max_files";
  case FindingCode::index_bitmap_out_of_range:
    return "index_bitmap_out_of_range";
  case FindingCode::index_bitmap_too_small:
    return "index_bitmap_too_small";
  case FindingCode::first_file_header_out_of_range:
    return "first_file_header_out_of_range";
  case FindingCode::header_table_out_of_range:
    return "header_table_out_of_range";
  case FindingCode::file_header_checksum_mismatch:
    return "file_header_checksum_mismatch";
  case FindingCode::header_offsets_non_monotonic:
    return "header_offsets_non_monotonic";
  case FindingCode::header_offset_out_of_bounds:
    return "header_offset_out_of_bounds";
  case FindingCode::invalid_map_size:
    return "invalid_map_size";
  case FindingCode::fm2_truncated:
    return "fm2_truncated";
  case FindingCode::fm2_invalid_format:
    return "fm2_invalid_format";
  case FindingCode::fm2_zero_block_count:
    return "fm2_zero_block_count";
  case FindingCode::fm2_lbn_range_overflow:
    return "fm2_lbn_range_overflow";
  case FindingCode::extension_fid_out_of_range:
    return "extension_fid_out_of_range";
  case FindingCode::extension_header_out_of_range:
    return "extension_header_out_of_range";
  case FindingCode::extension_header_checksum_mismatch:
    return "extension_header_checksum_mismatch";
  case FindingCode::extension_chain_cycle:
    return "extension_chain_cycle";
  case FindingCode::active_file_header_invalid:
    return "active_file_header_invalid";
  case FindingCode::storage_bitmap_unavailable:
    return "storage_bitmap_unavailable";
  case FindingCode::storage_bitmap_out_of_range:
    return "storage_bitmap_out_of_range";
  case FindingCode::mapped_lbn_marked_free:
    return "mapped_lbn_marked_free";
  case FindingCode::lbn_alias:
    return "lbn_alias";
  case FindingCode::directory_record_unaligned:
    return "directory_record_unaligned";
  case FindingCode::directory_record_out_of_bounds:
    return "directory_record_out_of_bounds";
  case FindingCode::directory_record_malformed:
    return "directory_record_malformed";
  case FindingCode::directory_cycle:
    return "directory_cycle";
  }
  return "unknown";
}

bool ScanReport::has_errors() const {
  for (const Finding &finding : findings) {
    if (finding.severity == Severity::error) {
      return true;
    }
  }
  return false;
}

ScanReport Scanner::scan(const std::uint8_t *image, std::size_t size) const {
  ScanReport report;
  report.image_size = size;
  report.total_sectors = static_cast<std::uint32_t>(size / kSectorSize);

  if (image == nullptr ||
      size < (static_cast<std::size_t>(options_.home_lbn) + 1) * kSectorSize) {
    add_finding(report, FindingCode::image_too_small, Severity::error,
                "image is too small to contain the requested home block", 0);
    return report;
  }
  if ((size % kSectorSize) != 0) {
    add_finding(report, FindingCode::image_too_small, Severity::warning,
                "image length is not a whole number of 512-byte sectors",
                size - size % kSectorSize);
  }

  const std::uint8_t *home_block = sector_ptr(image, size, options_.home_lbn);
  if (home_block == nullptr) {
    add_finding(report, FindingCode::home_block_out_of_range, Severity::error,
                "home block is outside the image",
                static_cast<std::uint64_t>(options_.home_lbn) * kSectorSize);
    return report;
  }

  const HomeFields home = parse_home(home_block);
  report.home.present = true;
  report.home.lbn = options_.home_lbn;
  report.home.structure_version = home.structure_version;
  report.home.structure_level = home.structure_level;
  report.home.cluster_factor = home.cluster;
  report.home.max_files = home.maxfiles;
  report.home.index_bitmap_lbn = home.ibmaplbn;
  report.home.index_bitmap_blocks = home.ibmapsize;

  const std::uint16_t computed_checksum1 = additive_sum(home_block, 29);
  const std::uint16_t computed_checksum2 = additive_sum(home_block, 255);
  report.home.checksum1_ok = computed_checksum1 == home.checksum1;
  report.home.checksum2_ok = computed_checksum2 == home.checksum2;

  if (!report.home.checksum1_ok) {
    add_finding(report, FindingCode::home_checksum1_mismatch, Severity::error,
                "home block first 16-bit additive checksum is incorrect",
                static_cast<std::uint64_t>(options_.home_lbn) * kSectorSize);
  }
  if (!report.home.checksum2_ok) {
    add_finding(report, FindingCode::home_checksum2_mismatch, Severity::error,
                "home block second 16-bit additive checksum is incorrect",
                static_cast<std::uint64_t>(options_.home_lbn) * kSectorSize +
                    kSectorSize - 2);
  }
  if (!report.home.checksum1_ok || !report.home.checksum2_ok) {
    return report;
  }
  report.volume_identified = true;

  if (home.structure_level != 2 && home.structure_level != 5) {
    add_finding(report, FindingCode::invalid_structure_level, Severity::error,
                "home block structure level is not ODS-2 or ODS-5",
                static_cast<std::uint64_t>(options_.home_lbn) * kSectorSize +
                    13);
  }
  if (home.cluster == 0 ||
      static_cast<std::uint64_t>(home.cluster) > report.total_sectors) {
    add_finding(report, FindingCode::invalid_cluster_factor, Severity::error,
                "home block cluster factor is invalid",
                static_cast<std::uint64_t>(options_.home_lbn) * kSectorSize +
                    14);
  }
  if (home.maxfiles == 0) {
    add_finding(report, FindingCode::invalid_max_files, Severity::error,
                "home block maximum file count is zero",
                static_cast<std::uint64_t>(options_.home_lbn) * kSectorSize +
                    28);
  }

  if (!sector_range_ok(home.ibmaplbn, home.ibmapsize, report.total_sectors)) {
    add_finding(report, FindingCode::index_bitmap_out_of_range, Severity::error,
                "index file bitmap lies outside the image",
                static_cast<std::uint64_t>(home.ibmaplbn) * kSectorSize,
                home.ibmaplbn);
  }

  const std::uint64_t required_bitmap_blocks =
      (static_cast<std::uint64_t>(home.maxfiles) + 4095u) / 4096u;
  if (home.ibmapsize < required_bitmap_blocks) {
    add_finding(report, FindingCode::index_bitmap_too_small, Severity::error,
                "index bitmap is too small for the advertised maximum file "
                "count",
                static_cast<std::uint64_t>(home.ibmaplbn) * kSectorSize,
                home.ibmaplbn);
  }

  const std::uint64_t first_header_lbn64 =
      static_cast<std::uint64_t>(home.ibmaplbn) + home.ibmapsize;
  if (first_header_lbn64 >= report.total_sectors) {
    add_finding(report, FindingCode::first_file_header_out_of_range,
                Severity::error,
                "first file header block lies outside the image",
                first_header_lbn64 * kSectorSize,
                static_cast<std::uint32_t>(
                    std::min<std::uint64_t>(first_header_lbn64, 0xFFFFFFFFu)));
    return report;
  }
  const std::uint32_t first_header_lbn =
      static_cast<std::uint32_t>(first_header_lbn64);
  report.home.first_file_header_lbn = first_header_lbn;

  std::vector<std::uint8_t> index_bitmap;
  if (sector_range_ok(home.ibmaplbn, home.ibmapsize, report.total_sectors) &&
      home.ibmapsize != 0) {
    index_bitmap.resize(static_cast<std::size_t>(home.ibmapsize) * kSectorSize);
    for (std::uint32_t i = 0; i < home.ibmapsize; ++i) {
      const std::uint8_t *source = sector_ptr(image, size, home.ibmaplbn + i);
      if (source == nullptr) {
        index_bitmap.clear();
        break;
      }
      std::copy(source, source + kSectorSize,
                index_bitmap.begin() +
                    static_cast<std::ptrdiff_t>(i) * kSectorSize);
    }
  }

  const std::uint32_t available_header_slots =
      report.total_sectors - first_header_lbn;
  std::uint64_t header_limit =
      std::min<std::uint64_t>(home.maxfiles, available_header_slots);
  if (options_.max_file_headers != 0) {
    header_limit =
        std::min<std::uint64_t>(header_limit, options_.max_file_headers);
  } else {
    header_limit = std::min<std::uint64_t>(header_limit, kMaxReasonableHeaders);
  }
  if (home.maxfiles > available_header_slots) {
    add_finding(report, FindingCode::header_table_out_of_range, Severity::error,
                "file header table extends beyond the image",
                static_cast<std::uint64_t>(first_header_lbn) * kSectorSize);
  }

  std::unordered_set<std::uint32_t> extension_slots;

  for (std::uint32_t file_number = 1; file_number <= header_limit;
       ++file_number) {
    if (!index_bitmap_bit(index_bitmap, file_number)) {
      continue;
    }
    if (extension_slots.count(file_number) != 0) {
      continue;
    }

    const std::uint32_t header_lbn = first_header_lbn + file_number - 1;
    const std::uint8_t *header_block = sector_ptr(image, size, header_lbn);
    if (header_block == nullptr) {
      add_finding(report, FindingCode::active_file_header_invalid,
                  Severity::error,
                  "active file header block is outside the image",
                  static_cast<std::uint64_t>(header_lbn) * kSectorSize,
                  header_lbn, file_number);
      continue;
    }

    const HeaderFields primary = parse_header(header_block);
    if (!primary.checksum_ok) {
      add_finding(report, FindingCode::file_header_checksum_mismatch,
                  Severity::error,
                  "file header 16-bit additive checksum is incorrect",
                  static_cast<std::uint64_t>(header_lbn) * kSectorSize +
                      kSectorSize - 2,
                  header_lbn, file_number, primary.segment);
      continue;
    }
    if (!validate_header_offsets(primary, report, file_number, primary.segment,
                                 static_cast<std::uint64_t>(header_lbn) *
                                     kSectorSize)) {
      continue;
    }

    FileInfo file;
    file.file_number = file_number;
    file.sequence = primary.fid_sequence;
    file.rvn = primary.fid_rvn;
    file.header_lbn = header_lbn;
    file.segment = primary.segment;
    file.active = true;
    file.directory = directory_flag(primary.filechar);
    file.header_checksum_ok = true;

    std::uint32_t running_vbn = 1;
    auto decode_header_map =
        [&](const HeaderFields &header, const std::uint8_t *block,
            std::uint32_t segment, std::uint32_t owner_file_number,
            std::uint32_t source_header_lbn) -> bool {
      if (header.mpoffset > header.acoffset) {
        return false;
      }
      std::size_t map_begin = static_cast<std::size_t>(header.mpoffset) * 2;
      std::size_t map_end = static_cast<std::size_t>(header.acoffset) * 2;
      if (header.map_inuse != 0) {
        const std::size_t declared_end =
            map_begin + static_cast<std::size_t>(header.map_inuse) * 2;
        map_end = std::min(map_end, declared_end);
      }
      if (map_end > kSectorSize) {
        map_end = kSectorSize;
      }

      std::size_t position = map_begin;
      while (position < map_end) {
        if (read_u16(block + position) == 0) {
          break;
        }
        Fm2DecodeResult decoded = decode_fm2(block, map_end, position);
        if (decoded.status == Fm2DecodeStatus::truncated) {
          add_finding(report, FindingCode::fm2_truncated, Severity::error,
                      "FM2 pointer is truncated at the end of the map area",
                      static_cast<std::uint64_t>(source_header_lbn) *
                              kSectorSize +
                          position,
                      0, owner_file_number, segment);
          return false;
        }
        if (decoded.status == Fm2DecodeStatus::invalid_format) {
          add_finding(report, FindingCode::fm2_invalid_format, Severity::error,
                      "FM2 format code is invalid",
                      static_cast<std::uint64_t>(source_header_lbn) *
                              kSectorSize +
                          position,
                      0, owner_file_number, segment);
          return false;
        }

        const Fm2Pointer &pointer = decoded.pointer;
        if (pointer.block_count == 0) {
          add_finding(report, FindingCode::fm2_zero_block_count,
                      Severity::error, "FM2 pointer has a zero block count",
                      static_cast<std::uint64_t>(source_header_lbn) *
                              kSectorSize +
                          position,
                      0, owner_file_number, segment);
          break;
        }

        if (!pointer.sparse &&
            !sector_range_ok(pointer.lbn, pointer.block_count,
                             report.total_sectors)) {
          add_finding(
              report, FindingCode::fm2_lbn_range_overflow, Severity::error,
              "FM2 LBN plus block count exceeds total sectors",
              static_cast<std::uint64_t>(source_header_lbn) * kSectorSize +
                  position,
              pointer.lbn, owner_file_number, segment);
        }

        Extent extent;
        extent.vbn = running_vbn;
        extent.lbn = pointer.lbn;
        extent.blocks = pointer.block_count;
        extent.format = pointer.format;
        extent.segment = segment;
        extent.sparse = pointer.sparse;
        file.extents.push_back(extent);
        running_vbn += pointer.block_count;
        position += static_cast<std::size_t>(pointer.words) * 2;
      }
      return true;
    };

    decode_header_map(primary, header_block, primary.segment, file_number,
                      header_lbn);

    HeaderFields current = primary;
    std::unordered_set<std::uint32_t> visited;
    visited.insert(file_number);
    while (current.ext_number != 0) {
      const std::uint32_t extension_number = current.ext_number;
      if (extension_number >= home.maxfiles) {
        add_finding(report, FindingCode::extension_fid_out_of_range,
                    Severity::error,
                    "extension header FID file number is outside the "
                    "advertised header range",
                    static_cast<std::uint64_t>(header_lbn) * kSectorSize,
                    header_lbn, file_number, current.segment);
        break;
      }
      if (extension_number > available_header_slots) {
        add_finding(report, FindingCode::extension_header_out_of_range,
                    Severity::error,
                    "extension file header block is outside the image",
                    static_cast<std::uint64_t>(first_header_lbn +
                                               extension_number - 1) *
                        kSectorSize,
                    first_header_lbn + extension_number - 1, file_number,
                    current.segment);
        break;
      }
      if (visited.count(extension_number) != 0) {
        add_finding(report, FindingCode::extension_chain_cycle, Severity::error,
                    "extension header chain contains a cycle",
                    static_cast<std::uint64_t>(first_header_lbn +
                                               extension_number - 1) *
                        kSectorSize,
                    first_header_lbn + extension_number - 1, file_number,
                    current.segment);
        break;
      }

      visited.insert(extension_number);
      const std::uint32_t extension_lbn =
          first_header_lbn + extension_number - 1;
      const std::uint8_t *extension_block =
          sector_ptr(image, size, extension_lbn);
      if (extension_block == nullptr) {
        add_finding(report, FindingCode::extension_header_out_of_range,
                    Severity::error,
                    "extension file header block is outside the image",
                    static_cast<std::uint64_t>(extension_lbn) * kSectorSize,
                    extension_lbn, file_number, current.segment);
        break;
      }

      const HeaderFields extension = parse_header(extension_block);
      if (!extension.checksum_ok) {
        add_finding(report, FindingCode::extension_header_checksum_mismatch,
                    Severity::error,
                    "extension file header checksum is incorrect",
                    static_cast<std::uint64_t>(extension_lbn) * kSectorSize +
                        kSectorSize - 2,
                    extension_lbn, file_number, extension.segment);
        break;
      }
      if (!validate_header_offsets(
              extension, report, file_number, extension.segment,
              static_cast<std::uint64_t>(extension_lbn) * kSectorSize)) {
        break;
      }

      extension_slots.insert(extension_number);
      decode_header_map(extension, extension_block, extension.segment,
                        file_number, extension_lbn);
      current = extension;
    }

    report.files.push_back(std::move(file));
  }

  const FileInfo *bitmap_file = nullptr;
  for (const FileInfo &file : report.files) {
    if (file.file_number == 4) {
      bitmap_file = &file;
      break;
    }
  }

  StorageBitmapView storage_bitmap;
  if (options_.check_storage_bitmap) {
    storage_bitmap = build_storage_bitmap(image, size, report, bitmap_file);
  }

  std::unordered_map<std::uint32_t, std::uint32_t> lbn_owner;
  std::set<std::pair<std::uint32_t, std::uint32_t>> reported_alias_pairs;
  for (const FileInfo &file : report.files) {
    for (const Extent &extent : file.extents) {
      if (extent.sparse || extent.blocks == 0) {
        continue;
      }
      bool free_reported = false;
      for (std::uint32_t i = 0; i < extent.blocks; ++i) {
        const std::uint64_t lbn64 = static_cast<std::uint64_t>(extent.lbn) + i;
        if (lbn64 >= report.total_sectors || lbn64 > 0xFFFFFFFFu) {
          break;
        }
        const std::uint32_t lbn = static_cast<std::uint32_t>(lbn64);

        if (storage_bitmap.available && !free_reported) {
          bool readable = false;
          const bool free = storage_bitmap.is_free(lbn, readable);
          if (readable && free) {
            add_finding(report, FindingCode::mapped_lbn_marked_free,
                        Severity::error,
                        "mapped LBN is marked free in the storage bitmap",
                        static_cast<std::uint64_t>(lbn) * kSectorSize, lbn,
                        file.file_number, extent.segment);
            free_reported = true;
          }
        }

        const auto owner = lbn_owner.find(lbn);
        if (owner == lbn_owner.end()) {
          lbn_owner.emplace(lbn, file.file_number);
        } else if (owner->second != file.file_number) {
          const std::uint32_t low = std::min(owner->second, file.file_number);
          const std::uint32_t high = std::max(owner->second, file.file_number);
          if (reported_alias_pairs.emplace(low, high).second) {
            add_finding(report, FindingCode::lbn_alias, Severity::error,
                        "LBN is mapped by more than one active file",
                        static_cast<std::uint64_t>(lbn) * kSectorSize, lbn,
                        file.file_number, extent.segment);
          }
        }
      }
    }
  }

  if (options_.check_directories) {
    scan_directories(image, size, report.files, report);
  }

  return report;
}

ScanReport scan_volume(const std::uint8_t *image, std::size_t size,
                       ScanOptions options) {
  return Scanner(options).scan(image, size);
}

} // namespace ods_scan
