// vdex_audit 核心实现：全部解析均为有界、只读、64 位算术。

#include "vdex_audit/vdex_audit.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <sstream>
#include <utility>

namespace vdex_audit {

namespace {

constexpr std::array<uint8_t, 4> kMagic = {'v', 'd', 'e', 'x'};

constexpr uint64_t kHeaderSize021 = 32;
constexpr uint64_t kHeaderSize027 = 12;
constexpr uint64_t kSectionHeaderSize = 12;

constexpr uint32_t kKindChecksum = 0;
constexpr uint32_t kKindDexFile = 1;
constexpr uint32_t kKindVerifierDeps = 2;
constexpr uint32_t kKindTypeLookup = 3;
constexpr uint32_t kKnownKindCount = 4;

constexpr uint64_t kDexHeaderSize = 112;          // sizeof(dex::Header)
constexpr uint64_t kDexFileSizeFieldOffset = 0x20;

constexpr uint64_t kU64Max = std::numeric_limits<uint64_t>::max();

// 小端、带边界检查的只读视图。任何越界读取都返回 false/nullptr，
// 调用方必须处理，绝不解引用越界指针。
class ByteReader {
 public:
  ByteReader(const uint8_t* data, std::size_t size) : data_(data), size_(size) {}

  std::size_t size() const { return size_; }

  bool readU32(std::size_t offset, uint32_t& out) const {
    if (offset > size_ || size_ - offset < 4) return false;
    const uint8_t* p = data_ + offset;
    out = static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
          (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
    return true;
  }

  const uint8_t* ptr(std::size_t offset, std::size_t len) const {
    if (len == 0) return nullptr;
    if (offset > size_ || len > size_ - offset) return nullptr;
    return data_ + offset;
  }

 private:
  const uint8_t* data_;
  std::size_t size_;
};

struct Range {
  uint64_t offset = 0;
  uint64_t length = 0;
};

struct Section {
  uint32_t kind = 0;
  uint32_t off32 = 0;
  uint32_t size32 = 0;
  uint64_t offset = 0;
  uint64_t length = 0;
  uint64_t entry_offset = 0;  // 12 字节节区表项在文件中的起点
  bool in_bounds = false;     // 未解绕且完整落在文件内
};

struct DexWalkResult {
  uint64_t cursor = 0;   // 步行结束后的游标（Quickening 表起点候选）
  uint32_t walked = 0;   // 完整校验的 DEX 切片数
  bool complete = false;  // 是否按 count 全部走完
};

void addFinding(Report& report, VulnCode code, uint64_t offset, uint64_t value,
                uint64_t length, std::string detail) {
  Finding finding;
  finding.code = code;
  finding.offset = offset;
  finding.value = value;
  finding.length = length;
  finding.detail = std::move(detail);
  report.findings.push_back(std::move(finding));
}

std::string toHex(uint64_t value) {
  std::ostringstream out;
  out << "0x" << std::hex << value;
  return out.str();
}

std::string kindName(uint32_t kind) {
  switch (kind) {
    case kKindChecksum: return "kChecksumSection";
    case kKindDexFile: return "kDexFileSection";
    case kKindVerifierDeps: return "kVerifierDepsSection";
    case kKindTypeLookup: return "kTypeLookupTableSection";
    default: return "kUnknownSection";
  }
}

// 校验 Quickening 偏移表。块布局约定：[tableOff, tableOff + 4*entryCount)
// 为 u32 偏移表，其后为记录载荷；表项是相对载荷起点的字节偏移，
// 最高位置位视为 int32 负偏移。
void checkQuickeningTable(Report& report, const ByteReader& reader,
                          uint64_t table_off, uint32_t entry_count,
                          uint64_t block_len, uint64_t file_size,
                          uint64_t truncation_offset) {
  const uint64_t table_bytes = uint64_t(entry_count) * 4u;
  if (table_bytes > block_len || table_off + table_bytes > file_size) {
    addFinding(report, VulnCode::QuickeningTableTruncated, truncation_offset,
               entry_count, block_len,
               "Quickening offset table needs " + std::to_string(table_bytes) +
                   " bytes (" + std::to_string(entry_count) +
                   " u32 entries) but the enclosing block provides " +
                   std::to_string(block_len) + " bytes");
    return;
  }

  const uint64_t payload_off = table_off + table_bytes;
  const uint64_t payload_len = block_len - table_bytes;

  for (uint32_t i = 0; i < entry_count; ++i) {
    const uint64_t entry_file_off = table_off + uint64_t(i) * 4u;
    uint32_t raw = 0;
    if (!reader.readU32(static_cast<std::size_t>(entry_file_off), raw)) {
      addFinding(report, VulnCode::QuickeningTableTruncated, entry_file_off, i, 4,
                 "Quickening table entry #" + std::to_string(i) + " is unreadable");
      return;
    }

    if ((raw & 0x80000000u) != 0) {
      const int32_t signed_offset = static_cast<int32_t>(raw);
      addFinding(report, VulnCode::QuickeningOffsetNegative, entry_file_off, raw, 0,
                 "Quickening offset entry #" + std::to_string(i) + " = " + toHex(raw) +
                     " interprets as int32 " + std::to_string(signed_offset) +
                     " (negative / out of range)");
      continue;
    }

    const uint64_t relative = raw;
    // 每条 Quickening 记录至少需要 8 字节记录头。
    if (relative + 8u > payload_len) {
      addFinding(report, VulnCode::QuickeningOffsetOutOfBounds, entry_file_off, raw,
                 payload_len,
                 "Quickening offset entry #" + std::to_string(i) + " points to payload+" +
                     toHex(relative) + " (absolute target " +
                     std::to_string(payload_off + relative) + ") but payload length is " +
                     std::to_string(payload_len) + " (8-byte record header must fit)");
    }
  }
}

// 在 DEX 节区间内按顺序步行 N 个内嵌 DEX 切片。
DexWalkResult auditDexSlices(Report& report, const ByteReader& reader,
                             const Options& options, uint64_t base,
                             uint64_t section_end, uint32_t count) {
  DexWalkResult result;
  result.cursor = base;
  const uint64_t file_size = reader.size();

  std::vector<Range> slices;
  slices.reserve(static_cast<std::size_t>(std::min<uint64_t>(count, 1024)));

  // 每个合法切片至少消耗 112 字节，据此给循环次数加一个文件大小上界，
  // 防止畸形 count 导致超长循环。
  const uint64_t section_span = section_end > base ? section_end - base : 0;
  const uint64_t max_iterations = section_span / kDexHeaderSize + 2u;

  uint32_t i = 0;
  for (; i < count && uint64_t(i) < max_iterations; ++i) {
    const uint64_t cursor = result.cursor;

    if (cursor + kDexHeaderSize > section_end ||
        cursor + kDexHeaderSize > file_size) {
      addFinding(report, VulnCode::DexHeaderTruncated, cursor, i, kDexHeaderSize,
                 "embedded DEX #" + std::to_string(i) + " header at offset " +
                     std::to_string(cursor) + " is truncated (need 112 bytes)");
      return result;
    }

    const uint8_t* magic = reader.ptr(static_cast<std::size_t>(cursor), 8);
    if (options.check_embedded_dex_magic && magic != nullptr &&
        std::memcmp(magic, "dex\n", 4) != 0) {
      uint32_t magic_word = 0;
      reader.readU32(static_cast<std::size_t>(cursor), magic_word);
      addFinding(report, VulnCode::DexBadMagic, cursor, magic_word, 8,
                 "embedded DEX #" + std::to_string(i) + " at offset " +
                     std::to_string(cursor) + " has magic " + toHex(magic_word) +
                     " (expected \"dex\\n\")");
    }

    uint32_t file_size_field = 0;
    reader.readU32(static_cast<std::size_t>(cursor + kDexFileSizeFieldOffset),
                    file_size_field);
    const uint64_t declared_file_size = file_size_field;

    if (declared_file_size < kDexHeaderSize) {
      addFinding(report, VulnCode::DexFileSizeInvalid,
                 cursor + kDexFileSizeFieldOffset, file_size_field, kDexHeaderSize,
                 "embedded DEX #" + std::to_string(i) + " header file_size=" +
                     std::to_string(file_size_field) + " is smaller than the 112-byte header");
    }

    const uint64_t slice_end = cursor + declared_file_size;
    if (slice_end > section_end || slice_end > file_size) {
      addFinding(report, VulnCode::DexSliceOutOfSection,
                 cursor + kDexFileSizeFieldOffset, file_size_field,
                 section_span,
                 "embedded DEX #" + std::to_string(i) + " slice [" +
                     std::to_string(cursor) + "," + std::to_string(slice_end) +
                     ") with header file_size=" + std::to_string(file_size_field) +
                     " escapes DEX section end " + std::to_string(section_end));
      return result;
    }

    const Range current{cursor, declared_file_size};
    for (const Range& previous : slices) {
      if (rangesOverlap(current.offset, current.length, previous.offset,
                        previous.length)) {
        addFinding(report, VulnCode::DexSliceOverlap, cursor, file_size_field, 0,
                   "adjacent DEX slice #" + std::to_string(i) + " [" +
                       std::to_string(cursor) + "," + std::to_string(slice_end) +
                       ") overlaps earlier slice [" + std::to_string(previous.offset) +
                       "," + std::to_string(previous.offset + previous.length) + ")");
        break;
      }
    }
    slices.push_back(current);
    result.walked = i + 1;

    // 单调推进；即使 file_size 被篡改为小于头长，也至少前进一个头。
    result.cursor = cursor + (declared_file_size >= kDexHeaderSize
                                  ? declared_file_size
                                  : kDexHeaderSize);
  }

  if (i < count) {
    addFinding(report, VulnCode::DexHeaderTruncated, result.cursor, count,
               section_span,
               "declared number_of_dex_files=" + std::to_string(count) +
                   " cannot be satisfied inside the DEX section (only " +
                   std::to_string(result.walked) + " complete slice(s))");
    return result;
  }

  result.complete = true;
  return result;
}

// 021 布局审计。
void audit021(const ByteReader& reader, Report& report, const Options& options) {
  const uint64_t file_size = reader.size();

  if (file_size < kHeaderSize021) {
    addFinding(report, VulnCode::HeaderTruncated, file_size, file_size,
               kHeaderSize021,
               "VDEX 021 fixed header is 32 bytes but file is only " +
                   std::to_string(file_size) + " bytes");
    return;
  }

  uint32_t dex_section_version = 0;
  uint32_t number_of_dex_files = 0;
  uint32_t verifier_deps_size = 0;
  uint32_t dex_size = 0;
  uint32_t dex_shared_data_size = 0;
  uint32_t quickening_info_size = 0;
  reader.readU32(8, dex_section_version);
  reader.readU32(12, number_of_dex_files);
  reader.readU32(16, verifier_deps_size);
  reader.readU32(20, dex_size);
  reader.readU32(24, dex_shared_data_size);
  reader.readU32(28, quickening_info_size);

  report.number_of_dex_files = number_of_dex_files;
  report.verifier_deps_size = verifier_deps_size;
  (void)dex_section_version;  // ASCII 节版本标签，规范未定义安全不变量

  // 校验和数组紧随 32 字节头，共 N 个 u32。
  const uint64_t checksum_off = kHeaderSize021;
  const uint64_t checksum_bytes = uint64_t(number_of_dex_files) * 4u;
  if (checksum_off + checksum_bytes > file_size) {
    addFinding(report, VulnCode::ChecksumArrayOutOfBounds, checksum_off,
               number_of_dex_files, checksum_bytes,
               "number_of_dex_files=" + std::to_string(number_of_dex_files) +
                   " implies a " + std::to_string(checksum_bytes) +
                   "-byte checksum array at offset 32, exceeding file size " +
                   std::to_string(file_size));
  }

  // DexSection 三个连续块 + Verifier Deps 块的链式偏移（全部 u64 运算）。
  const uint64_t dex_off = checksum_off + checksum_bytes;
  const uint64_t dex_end = dex_off + uint64_t(dex_size);
  const uint64_t shared_off = dex_end;
  const uint64_t shared_end = shared_off + uint64_t(dex_shared_data_size);
  const uint64_t quickening_off = shared_end;
  const uint64_t quickening_end = quickening_off + uint64_t(quickening_info_size);
  const uint64_t deps_off = quickening_end;

  if (dex_end > file_size) {
    addFinding(report, VulnCode::DeclaredRangeOutOfBounds, 20, dex_size,
               dex_end - dex_off,
               "DexSectionHeader.dex_size declares block [" +
                   std::to_string(dex_off) + "," + std::to_string(dex_end) +
                   ") beyond EOF " + std::to_string(file_size));
  }
  if (shared_end > file_size) {
    addFinding(report, VulnCode::DeclaredRangeOutOfBounds, 24,
               dex_shared_data_size, shared_end - shared_off,
               "DexSectionHeader.dex_shared_data_size block exceeds EOF");
  }
  if (quickening_end > file_size) {
    addFinding(report, VulnCode::DeclaredRangeOutOfBounds, 28,
               quickening_info_size, quickening_end - quickening_off,
               "DexSectionHeader.quickening_info_size block exceeds EOF");
  }

  auditDexSlices(report, reader, options, dex_off, dex_end, number_of_dex_files);

  if (quickening_info_size != 0 || number_of_dex_files != 0) {
    checkQuickeningTable(report, reader, quickening_off, number_of_dex_files,
                         quickening_info_size, file_size, 28);
  }

  // 内存预分配炸弹：头部声明的 verifier_deps_size 若超过 Deps 起点到 EOF
  // 的剩余字节，宿主若按该值 reserve/resize 即可能耗尽内存。
  const uint64_t residual = deps_off <= file_size ? file_size - deps_off : 0;
  if (uint64_t(verifier_deps_size) > residual) {
    addFinding(report, VulnCode::VerifierDepsSizeBomb, 16, verifier_deps_size,
               residual,
               "header verifier_deps_size=" + std::to_string(verifier_deps_size) +
                   " exceeds the " + std::to_string(residual) +
                   " byte(s) remaining from verifier-deps offset " +
                   std::to_string(deps_off) + " to EOF (preallocation bomb)");
  }
  if (options.max_declared_verifier_deps != 0 &&
      uint64_t(verifier_deps_size) > options.max_declared_verifier_deps) {
    addFinding(report, VulnCode::VerifierDepsSizeBomb, 16, verifier_deps_size,
               options.max_declared_verifier_deps,
               "verifier_deps_size exceeds configured absolute cap");
  }
}

// 027 节区表布局审计。
void audit027(const ByteReader& reader, Report& report, const Options& options) {
  const uint64_t file_size = reader.size();

  if (file_size < kHeaderSize027) {
    addFinding(report, VulnCode::HeaderTruncated, file_size, file_size,
               kHeaderSize027,
               "VDEX 027 header is 12 bytes but file is only " +
                   std::to_string(file_size) + " bytes");
    return;
  }

  uint32_t number_of_sections = 0;
  if (!reader.readU32(8, number_of_sections)) {
    addFinding(report, VulnCode::HeaderTruncated, 8, 0, 4,
               "number_of_sections field at offset 8 is unreadable");
    return;
  }
  report.number_of_sections = number_of_sections;

  const uint64_t table_bytes = uint64_t(number_of_sections) * kSectionHeaderSize;
  const uint64_t table_end = kHeaderSize027 + table_bytes;
  const uint64_t readable_entries =
      (file_size >= kHeaderSize027)
          ? (file_size - kHeaderSize027) / kSectionHeaderSize
          : 0;

  if (table_end > file_size) {
    const uint64_t first_missing =
        kHeaderSize027 + readable_entries * kSectionHeaderSize;
    addFinding(report, VulnCode::SectionTableTruncated, first_missing,
               number_of_sections, table_bytes,
               "number_of_sections=" + std::to_string(number_of_sections) +
                   " implies a " + std::to_string(table_bytes) +
                   "-byte section table ending at " + std::to_string(table_end) +
                   " but file size is " + std::to_string(file_size));
  }

  // 只循环文件中实际完整存在的表项；循环次数受文件大小约束，
  // 绝不按不可信的 number_of_sections 无界遍历或分配。
  const uint64_t process_count =
      std::min<uint64_t>(number_of_sections, readable_entries);

  std::vector<Section> sections;
  sections.reserve(static_cast<std::size_t>(
      std::min<uint64_t>(process_count, 4096)));

  for (uint64_t i = 0; i < process_count; ++i) {
    const uint64_t entry_off = kHeaderSize027 + i * kSectionHeaderSize;
    uint32_t kind = 0;
    uint32_t offset32 = 0;
    uint32_t size32 = 0;
    reader.readU32(static_cast<std::size_t>(entry_off + 0), kind);
    reader.readU32(static_cast<std::size_t>(entry_off + 4), offset32);
    reader.readU32(static_cast<std::size_t>(entry_off + 8), size32);

    Section section;
    section.kind = kind;
    section.off32 = offset32;
    section.size32 = size32;
    section.offset = offset32;
    section.length = size32;
    section.entry_offset = entry_off;

    const uint64_t sum = uint64_t(offset32) + uint64_t(size32);
    if (sum > 0xFFFFFFFFULL) {
      section.in_bounds = false;
      addFinding(report, VulnCode::SectionOffsetWrap32, entry_off + 4, offset32,
                 size32,
                 "section #" + std::to_string(i) + " kind=" + kindName(kind) +
                     ": section_offset=" + toHex(offset32) + " + section_size=" +
                     toHex(size32) + " wraps the u32 sum to " +
                     toHex(static_cast<uint32_t>(sum)));
      if (sum > file_size) {
        addFinding(report, VulnCode::SectionOutOfBounds, entry_off + 4, offset32,
                   size32,
                   "section #" + std::to_string(i) +
                       " unwrapped range end " + std::to_string(sum) +
                       " also exceeds file size " + std::to_string(file_size));
      }
    } else if (sum > file_size) {
      section.in_bounds = false;
      addFinding(report, VulnCode::SectionOutOfBounds, entry_off + 4, offset32,
                 size32,
                 "section #" + std::to_string(i) + " kind=" + kindName(kind) +
                     " range [" + std::to_string(offset32) + "," +
                     std::to_string(sum) + ") exceeds file size " +
                     std::to_string(file_size));
    } else {
      section.in_bounds = true;
    }

    if (kind >= kKnownKindCount) {
      addFinding(report, VulnCode::InvalidSectionKind, entry_off, kind, 0,
                 "section #" + std::to_string(i) + " declares unknown section_kind=" +
                     std::to_string(kind));
    }

    sections.push_back(section);
  }

  // 节区与头部/节区表区域重叠。
  if (options.check_section_header_overlap) {
    for (const Section& section : sections) {
      if (!section.in_bounds) continue;
      if (rangesOverlap(section.offset, section.length, 0, table_end)) {
        addFinding(report, VulnCode::SectionOverlapsHeader,
                   section.entry_offset + 4, section.off32, section.size32,
                   "section kind=" + kindName(section.kind) + " range [" +
                       std::to_string(section.offset) + "," +
                       std::to_string(section.offset + section.length) +
                       ") overlaps header/section-table region [0," +
                       std::to_string(table_end) + ")");
      }
    }
  }

  // 节区两两重叠（半开区间，首尾相接合法）。
  for (std::size_t i = 0; i < sections.size(); ++i) {
    for (std::size_t j = i + 1; j < sections.size(); ++j) {
      const Section& a = sections[i];
      const Section& b = sections[j];
      if (!a.in_bounds || !b.in_bounds) continue;
      if (rangesOverlap(a.offset, a.length, b.offset, b.length)) {
        const uint64_t overlap_lo = std::max(a.offset, b.offset);
        const uint64_t overlap_hi =
            std::min(a.offset + a.length, b.offset + b.length);
        addFinding(report, VulnCode::SectionOverlap, b.entry_offset + 4,
                   b.off32, b.length,
                   "section #" + std::to_string(i) + " (" + kindName(a.kind) +
                       ") and section #" + std::to_string(j) + " (" +
                       kindName(b.kind) + ") overlap on [" +
                       std::to_string(overlap_lo) + "," +
                       std::to_string(overlap_hi) + ")");
      }
    }
  }

  // 单值 kind 重复声明。
  for (uint32_t kind = 0; kind < kKnownKindCount; ++kind) {
    bool seen = false;
    for (const Section& section : sections) {
      if (section.kind != kind) continue;
      if (seen) {
        addFinding(report, VulnCode::DuplicateSectionKind,
                   section.entry_offset, kind, 0,
                   "single-value section_kind " + kindName(kind) + " (" +
                       std::to_string(kind) + ") is declared by more than one entry");
      }
      seen = true;
    }
  }

  const Section* checksum_section = nullptr;
  const Section* dex_section = nullptr;
  const Section* deps_section = nullptr;
  for (const Section& section : sections) {
    if (section.kind == kKindChecksum && checksum_section == nullptr)
      checksum_section = &section;
    if (section.kind == kKindDexFile && dex_section == nullptr)
      dex_section = &section;
    if (section.kind == kKindVerifierDeps && deps_section == nullptr)
      deps_section = &section;
  }

  // Checksum 数组大小 ↔ DEX 数量。
  uint32_t dex_count = 0;
  bool checksum_size_valid = true;
  if (checksum_section != nullptr) {
    if (checksum_section->length % 4u != 0) {
      checksum_size_valid = false;
      addFinding(report, VulnCode::ChecksumArraySizeMismatch,
                 checksum_section->entry_offset + 8, checksum_section->size32,
                 checksum_section->length,
                 "kChecksumSection section_size=" +
                     std::to_string(checksum_section->length) +
                     " is not a multiple of the 4-byte checksum array element");
    } else {
      dex_count = static_cast<uint32_t>(checksum_section->length / 4u);
      report.number_of_dex_files = dex_count;
    }
  }

  // DEX 节内部切片步行 + 尾部 Quickening 表。
  if (dex_section != nullptr && dex_section->in_bounds) {
    const uint64_t dex_base = dex_section->offset;
    const uint64_t dex_end = dex_base + dex_section->length;
    const DexWalkResult walk =
        auditDexSlices(report, reader, options, dex_base, dex_end, dex_count);

    bool dex_count_conflict = false;
    // 校验和声明的 DEX 数走完后，若仍有一个完整且魔数正确的 DEX 头，
    // 说明 checksum 数组与实际 DEX 切片数量不匹配。
    if (checksum_section != nullptr && checksum_size_valid && walk.complete &&
        walk.walked == dex_count) {
      const uint64_t probe = walk.cursor;
      if (probe + kDexHeaderSize <= dex_end && probe + kDexHeaderSize <= file_size) {
        const uint8_t* magic = reader.ptr(static_cast<std::size_t>(probe), 8);
        uint32_t probe_file_size = 0;
        reader.readU32(
            static_cast<std::size_t>(probe + kDexFileSizeFieldOffset),
            probe_file_size);
        if (magic != nullptr && std::memcmp(magic, "dex\n", 4) == 0 &&
            probe_file_size >= kDexHeaderSize &&
            probe + uint64_t(probe_file_size) <= dex_end) {
          addFinding(report, VulnCode::ChecksumArraySizeMismatch,
                     checksum_section->entry_offset + 8, dex_count,
                     checksum_section->length,
                     "kChecksumSection declares " + std::to_string(dex_count) +
                         " 4-byte checksums but kDexFileSection contains an "
                         "additional valid DEX slice at offset " +
                         std::to_string(probe));
          dex_count_conflict = true;
        }
      }
    }

    // 我们的布局约定中 Quickening 表紧跟 N 个 DEX 切片，位于 DEX 节尾部。
    // 数量不一致时游标语义不可信，跳过表解析以免产生次生误报。
    if (walk.complete && !dex_count_conflict && dex_count > 0 &&
        walk.cursor < dex_end) {
      checkQuickeningTable(report, reader, walk.cursor, dex_count,
                            dex_end - walk.cursor, file_size,
                            dex_section->entry_offset + 8);
    }
  }

  if (deps_section != nullptr) {
    if (!deps_section->in_bounds) {
      addFinding(report, VulnCode::VerifierDepsOutOfBounds,
                 deps_section->entry_offset + 4, deps_section->off32,
                 deps_section->size32,
                 "kVerifierDepsSection range is not fully contained in the file");
    } else if (options.max_declared_verifier_deps != 0 &&
               deps_section->length > options.max_declared_verifier_deps) {
      addFinding(report, VulnCode::VerifierDepsSizeBomb,
                 deps_section->entry_offset + 8, deps_section->size32,
                 options.max_declared_verifier_deps,
                 "kVerifierDepsSection size exceeds the configured absolute cap");
    }
  }
}

Report runAudit(const uint8_t* data, std::size_t size, const Options& options) {
  Report report;
  report.file_size = size;
  const ByteReader reader(data, size);

  if (size < 4) {
    addFinding(report, VulnCode::FileTooShort, 0, size, 4,
              "file is only " + std::to_string(size) +
                  " byte(s); cannot read the 4-byte \"vdex\" magic");
    return report;
  }

  const uint8_t* magic = reader.ptr(0, 4);
  if (magic == nullptr || std::memcmp(magic, kMagic.data(), kMagic.size()) != 0) {
    uint32_t magic_word = 0;
    reader.readU32(0, magic_word);
    addFinding(report, VulnCode::BadMagic, 0, magic_word, 4,
              "expected little-endian magic bytes \"vdex\" (0x78656476)");
    return report;
  }

  uint32_t version_raw = 0;
  if (!reader.readU32(4, version_raw)) {
    addFinding(report, VulnCode::HeaderTruncated, 4, 0, 4,
               "version field at offset 4 is truncated");
    return report;
  }

  VersionTag version = VersionTag::Unknown;
  const uint8_t* version_bytes = reader.ptr(4, 4);
  if (version_bytes != nullptr && version_bytes[0] == '0' &&
      version_bytes[1] == '2') {
    if (version_bytes[2] == '1') {
      version = VersionTag::V021;
      report.version_raw = 21;
    } else if (version_bytes[2] == '7') {
      version = VersionTag::V027;
      report.version_raw = 27;
    }
  } else if (version_raw == 21) {
    version = VersionTag::V021;
    report.version_raw = 21;
  } else if (version_raw == 27) {
    version = VersionTag::V027;
    report.version_raw = 27;
  }

  report.version = version;
  if (version == VersionTag::Unknown) {
    addFinding(report, VulnCode::UnsupportedVersion, 4, version_raw, 4,
               "vdex_version is not a supported 021/027 section-table layout "
               "(accepted encodings: ASCII \"021\\0\"/\"027\\0\", "
               "or little-endian u32 21/27)");
    return report;
  }

  if (version == VersionTag::V021) {
    audit021(reader, report, options);
  } else {
    audit027(reader, report, options);
  }
  return report;
}

}  // namespace

bool rangesOverlap(uint64_t a_offset, uint64_t a_length, uint64_t b_offset,
                   uint64_t b_length) {
  if (a_length == 0 || b_length == 0) return false;
  // 溢出安全的半开区间相交判定：a < b_end 且 b < a_end。
  auto end_exceeds = [](uint64_t offset, uint64_t length, uint64_t other) {
    if (offset > kU64Max - length) return true;  // 端点回绕，按覆盖处理
    return offset + length > other;
  };
  return end_exceeds(a_offset, a_length, b_offset) &&
         end_exceeds(b_offset, b_length, a_offset);
}

Report audit(const uint8_t* data, std::size_t size, const Options& options) {
  Report report = runAudit(data, size, options);
  report.safe = report.findings.empty();
  return report;
}

Report auditBytes(const std::vector<uint8_t>& bytes, const Options& options) {
  return audit(bytes.data(), bytes.size(), options);
}

Report auditFile(const std::string& path, const Options& options) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    Report report;
    addFinding(report, VulnCode::ReadFailed, 0, 0, 0,
               "cannot open VDEX file for reading: " + path);
    report.safe = false;
    return report;
  }

  file.seekg(0, std::ios::end);
  const std::streamoff stream_size = file.tellg();
  if (stream_size < 0) {
    Report report;
    addFinding(report, VulnCode::ReadFailed, 0, 0, 0,
               "cannot determine size of VDEX file: " + path);
    report.safe = false;
    return report;
  }
  file.seekg(0, std::ios::beg);

  std::vector<uint8_t> buffer(static_cast<std::size_t>(stream_size));
  if (stream_size > 0) {
    file.read(reinterpret_cast<char*>(buffer.data()), stream_size);
    if (!file) {
      Report report;
      addFinding(report, VulnCode::ReadFailed, 0,
                 static_cast<uint64_t>(stream_size), 0,
                 "short read while loading VDEX file: " + path);
      report.safe = false;
      return report;
    }
  }
  return audit(buffer.data(), buffer.size(), options);
}

bool Report::has(VulnCode code) const { return first(code) != nullptr; }

std::size_t Report::count(VulnCode code) const {
  std::size_t result = 0;
  for (const Finding& finding : findings) {
    if (finding.code == code) ++result;
  }
  return result;
}

const Finding* Report::first(VulnCode code) const {
  for (const Finding& finding : findings) {
    if (finding.code == code) return &finding;
  }
  return nullptr;
}

const char* vulnCodeName(VulnCode code) {
  switch (code) {
    case VulnCode::Safe: return "Safe";
    case VulnCode::FileTooShort: return "FileTooShort";
    case VulnCode::BadMagic: return "BadMagic";
    case VulnCode::UnsupportedVersion: return "UnsupportedVersion";
    case VulnCode::HeaderTruncated: return "HeaderTruncated";
    case VulnCode::SectionTableTruncated: return "SectionTableTruncated";
    case VulnCode::InvalidSectionKind: return "InvalidSectionKind";
    case VulnCode::DeclaredRangeOutOfBounds: return "DeclaredRangeOutOfBounds";
    case VulnCode::SectionOffsetWrap32: return "SectionOffsetWrap32";
    case VulnCode::SectionOutOfBounds: return "SectionOutOfBounds";
    case VulnCode::SectionOverlap: return "SectionOverlap";
    case VulnCode::SectionOverlapsHeader: return "SectionOverlapsHeader";
    case VulnCode::DuplicateSectionKind: return "DuplicateSectionKind";
    case VulnCode::ChecksumArraySizeMismatch: return "ChecksumArraySizeMismatch";
    case VulnCode::ChecksumArrayOutOfBounds: return "ChecksumArrayOutOfBounds";
    case VulnCode::DexHeaderTruncated: return "DexHeaderTruncated";
    case VulnCode::DexBadMagic: return "DexBadMagic";
    case VulnCode::DexFileSizeInvalid: return "DexFileSizeInvalid";
    case VulnCode::DexSliceOutOfSection: return "DexSliceOutOfSection";
    case VulnCode::DexSliceOverlap: return "DexSliceOverlap";
    case VulnCode::QuickeningTableTruncated: return "QuickeningTableTruncated";
    case VulnCode::QuickeningOffsetNegative: return "QuickeningOffsetNegative";
    case VulnCode::QuickeningOffsetOutOfBounds: return "QuickeningOffsetOutOfBounds";
    case VulnCode::VerifierDepsSizeBomb: return "VerifierDepsSizeBomb";
    case VulnCode::VerifierDepsOutOfBounds: return "VerifierDepsOutOfBounds";
    case VulnCode::ReadFailed: return "ReadFailed";
    case VulnCode::InternalError: return "InternalError";
  }
  return "UnknownCode";
}

const char* vulnCodeDescription(VulnCode code) {
  switch (code) {
    case VulnCode::Safe: return "容器结构完整，未发现不变量破坏";
    case VulnCode::FileTooShort: return "文件短于魔数字段";
    case VulnCode::BadMagic: return "魔数不是 vdex";
    case VulnCode::UnsupportedVersion: return "不支持的 VDEX 版本标签";
    case VulnCode::HeaderTruncated: return "头部字段超出文件末尾";
    case VulnCode::SectionTableTruncated: return "节区表数组声明长度超出文件";
    case VulnCode::InvalidSectionKind: return "未知 section_kind";
    case VulnCode::DeclaredRangeOutOfBounds: return "021 头部声明的块区间超出文件";
    case VulnCode::SectionOffsetWrap32: return "section_offset+section_size 发生 32 位无符号回绕";
    case VulnCode::SectionOutOfBounds: return "节区区间超出文件总长度";
    case VulnCode::SectionOverlap: return "多个节区区间互相重叠";
    case VulnCode::SectionOverlapsHeader: return "节区与头部/节区表区域重叠";
    case VulnCode::DuplicateSectionKind: return "同一单值 section_kind 重复声明";
    case VulnCode::ChecksumArraySizeMismatch: return "校验和数组大小与 DEX 数量不匹配";
    case VulnCode::ChecksumArrayOutOfBounds: return "校验和数组超出文件";
    case VulnCode::DexHeaderTruncated: return "内嵌 DEX 头读取不完整";
    case VulnCode::DexBadMagic: return "内嵌 DEX 魔数非法";
    case VulnCode::DexFileSizeInvalid: return "DEX 头 file_size 非法";
    case VulnCode::DexSliceOutOfSection: return "DEX 切片越出 DEX 节边界";
    case VulnCode::DexSliceOverlap: return "相邻 DEX 切片区间重叠";
    case VulnCode::QuickeningTableTruncated: return "Quickening 偏移表被截断";
    case VulnCode::QuickeningOffsetNegative: return "Quickening 偏移为负（int32）";
    case VulnCode::QuickeningOffsetOutOfBounds: return "Quickening 偏移指向块外";
    case VulnCode::VerifierDepsSizeBomb: return "verifier_deps_size 远超剩余字节（内存预分配炸弹）";
    case VulnCode::VerifierDepsOutOfBounds: return "Verifier Deps 区间超出文件";
    case VulnCode::ReadFailed: return "文件读取失败";
    case VulnCode::InternalError: return "库内部错误";
  }
  return "未知漏洞码";
}

std::string formatFinding(const Finding& finding) {
  std::ostringstream out;
  out << "[VDEX-" << static_cast<uint32_t>(finding.code) << " "
      << vulnCodeName(finding.code) << "] offset=" << finding.offset
      << "(0x" << std::hex << finding.offset << std::dec << ")"
      << " value=" << finding.value << "(0x" << std::hex << finding.value
      << std::dec << ")";
  if (finding.length != 0) {
    out << " length=" << finding.length;
  }
  out << " : " << finding.detail;
  return out.str();
}

std::string formatReport(const Report& report) {
  std::ostringstream out;
  out << "VDEX audit: version=";
  switch (report.version) {
    case VersionTag::V021: out << "021"; break;
    case VersionTag::V027: out << "027"; break;
    default: out << "unknown(raw=" << report.version_raw << ")"; break;
  }
  out << " file_size=" << report.file_size
      << " dex_files=" << report.number_of_dex_files
      << " sections=" << report.number_of_sections
      << " findings=" << report.findings.size() << "\n";
  if (report.findings.empty()) {
    out << "SAFE: no structural invariant violation detected\n";
  } else {
    for (const Finding& finding : report.findings) {
      out << "  " << formatFinding(finding) << "\n";
    }
  }
  return out.str();
}

}  // namespace vdex_audit
