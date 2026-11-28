#include "elf_audit/elf_audit.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace elf_audit {
namespace {

constexpr std::uint32_t kPtLoad = 1;
constexpr std::uint32_t kPtDynamic = 2;

constexpr std::uint32_t kPfWrite = 2;
constexpr std::uint32_t kPfRead = 4;

constexpr std::uint32_t kShtDynsym = 11;

constexpr std::uint64_t kDtNull = 0;
constexpr std::uint64_t kDtHash = 4;
constexpr std::uint64_t kDtStrtab = 5;
constexpr std::uint64_t kDtSymtab = 6;
constexpr std::uint64_t kDtStrsz = 10;
constexpr std::uint64_t kDtSyment = 11;
constexpr std::uint64_t kDtGnuHash = 0x6ffffef5ULL;
constexpr std::uint64_t kDtVersym = 0x6ffffff0ULL;

constexpr std::uint32_t kStbGlobal = 1;
constexpr std::uint32_t kStbWeak = 2;
constexpr std::uint32_t kStbGnuUnique = 10;
constexpr std::uint32_t kStvDefault = 0;
constexpr std::uint32_t kStvProtected = 3;

constexpr std::uint64_t kElfHeaderSize = 64;
constexpr std::uint64_t kProgramHeaderSize = 56;
constexpr std::uint64_t kSectionHeaderSize = 64;
constexpr std::uint64_t kSymbolSize = 24;
constexpr std::uint64_t kDynamicEntrySize = 16;

constexpr std::uint8_t kElfClass64 = 2;
constexpr std::uint8_t kElfDataLittleEndian = 1;
constexpr std::uint8_t kElfVersionCurrent = 1;
constexpr std::uint16_t kEtExec = 2;
constexpr std::uint16_t kEtDyn = 3;

struct LoadSegment {
  std::uint64_t vaddr{0};
  std::uint64_t offset{0};
  std::uint64_t filesz{0};
  std::uint64_t memsz{0};
  std::uint32_t flags{0};
};

struct HeaderInfo {
  std::uint64_t phoff{0};
  std::uint64_t shoff{0};
  std::uint16_t phentsize{0};
  std::uint16_t phnum{0};
  std::uint16_t shentsize{0};
  std::uint16_t shnum{0};
};

struct DynamicInfo {
  bool has_symtab{false};
  bool has_syment{false};
  bool has_strtab{false};
  bool has_strsz{false};
  bool has_hash{false};
  bool has_gnu_hash{false};
  bool has_versym{false};
  std::uint64_t symtab{0};
  std::uint64_t syment{0};
  std::uint64_t strtab{0};
  std::uint64_t strsz{0};
  std::uint64_t hash{0};
  std::uint64_t gnu_hash{0};
  std::uint64_t versym{0};
};

struct MappedRange {
  std::uint64_t va{0};
  std::uint64_t file_offset{0};
  std::uint64_t size{0};
  std::uint64_t bytes_to_segment_end{0};
};

struct SysvInfo {
  std::uint64_t file_offset{0};
  std::uint64_t buckets_offset{0};
  std::uint64_t chains_offset{0};
  std::uint32_t nbucket{0};
  std::uint32_t nchain{0};
};

struct GnuInfo {
  std::uint64_t va{0};
  std::uint64_t file_offset{0};
  std::uint64_t bloom_offset{0};
  std::uint64_t buckets_offset{0};
  std::uint64_t chains_va{0};
  std::uint64_t chains_offset{0};
  std::uint32_t nbuckets{0};
  std::uint32_t symoffset{0};
  std::uint32_t bloom_size{0};
  std::uint32_t bloom_shift{0};
};

struct SymbolInfo {
  std::uint32_t name{0};
  std::uint8_t info{0};
  std::uint8_t other{0};
  std::uint16_t shndx{0};
};

class Parser {
 public:
  Parser(const std::uint8_t* data, std::size_t size)
      : data_(data), size_(size) {}

  AuditReport run(const AuditOptions& options) {
    options_ = options;
    if (!parse_header() || !parse_program_headers() || !parse_dynamic() ||
        !parse_sysv_hash() || !parse_gnu_header() || !resolve_symbol_count() ||
        !finish_gnu_mapping() || !load_symbols() || !audit_gnu_hash() ||
        !audit_sysv_hash() || !cross_check_hashes() || !audit_versym()) {
      report_.ok = false;
      return std::move(report_);
    }
    report_.ok = report_.diagnostics.empty();
    return std::move(report_);
  }

 private:
  bool fail(ErrorCode code, std::uint64_t offset, std::string message) {
    report_.diagnostics.push_back(Diagnostic{code, offset, std::move(message)});
    report_.ok = false;
    return false;
  }

  std::uint64_t file_size() const {
    return static_cast<std::uint64_t>(size_);
  }

  bool range_ok(std::uint64_t offset, std::uint64_t length) const {
    const std::uint64_t total = file_size();
    return offset <= total && length <= total - offset;
  }

  bool read_u8(std::uint64_t offset, std::uint8_t& value) const {
    if (!range_ok(offset, 1)) {
      return false;
    }
    value = data_[static_cast<std::size_t>(offset)];
    return true;
  }

  bool read_le(std::uint64_t offset, std::size_t width,
               std::uint64_t& value) const {
    if (!range_ok(offset, static_cast<std::uint64_t>(width))) {
      return false;
    }
    const std::size_t base = static_cast<std::size_t>(offset);
    std::uint64_t result = 0;
    for (std::size_t i = 0; i < width; ++i) {
      result |= static_cast<std::uint64_t>(data_[base + i]) << (8U * i);
    }
    value = result;
    return true;
  }

  bool read_u16(std::uint64_t offset, std::uint16_t& value) const {
    std::uint64_t raw = 0;
    if (!read_le(offset, 2, raw)) {
      return false;
    }
    value = static_cast<std::uint16_t>(raw);
    return true;
  }

  bool read_u32(std::uint64_t offset, std::uint32_t& value) const {
    std::uint64_t raw = 0;
    if (!read_le(offset, 4, raw)) {
      return false;
    }
    value = static_cast<std::uint32_t>(raw);
    return true;
  }

  bool read_u64(std::uint64_t offset, std::uint64_t& value) const {
    return read_le(offset, 8, value);
  }

  static bool checked_add(std::uint64_t left, std::uint64_t right,
                          std::uint64_t& result) {
    if (left > std::numeric_limits<std::uint64_t>::max() - right) {
      return false;
    }
    result = left + right;
    return true;
  }

  static bool checked_mul(std::uint64_t left, std::uint64_t right,
                          std::uint64_t& result) {
    if (left != 0 &&
        right > std::numeric_limits<std::uint64_t>::max() / left) {
      return false;
    }
    result = left * right;
    return true;
  }

  static bool ranges_overlap(std::uint64_t first_start,
                             std::uint64_t first_size,
                             std::uint64_t second_start,
                             std::uint64_t second_size) {
    if (first_size == 0 || second_size == 0) {
      return false;
    }
    std::uint64_t first_end = 0;
    std::uint64_t second_end = 0;
    if (!checked_add(first_start, first_size, first_end) ||
        !checked_add(second_start, second_size, second_end)) {
      return true;
    }
    return first_start < second_end && second_start < first_end;
  }

  bool parse_header() {
    if (size_ < static_cast<std::size_t>(kElfHeaderSize)) {
      return fail(ErrorCode::kFileTooSmall, 0,
                  "image is smaller than an ELF64 header");
    }
    const std::uint8_t magic[4] = {0x7fU, static_cast<std::uint8_t>('E'),
                                   static_cast<std::uint8_t>('L'),
                                   static_cast<std::uint8_t>('F')};
    for (std::size_t i = 0; i < 4; ++i) {
      if (data_[i] != magic[i]) {
        return fail(ErrorCode::kBadElfMagic, 0, "invalid ELF magic");
      }
    }
    if (data_[4] != kElfClass64) {
      return fail(ErrorCode::kUnsupportedElfClass, 4,
                  "only ELF64 images are supported");
    }
    if (data_[5] != kElfDataLittleEndian) {
      return fail(ErrorCode::kUnsupportedElfEncoding, 5,
                  "only little-endian images are supported");
    }
    if (data_[6] != kElfVersionCurrent) {
      return fail(ErrorCode::kUnsupportedElfVersion, 6,
                  "unsupported ELF identification version");
    }

    std::uint16_t type = 0;
    std::uint16_t version = 0;
    std::uint16_t ehsize = 0;
    std::uint16_t shentsize = 0;
    std::uint16_t shnum = 0;
    if (!read_u16(16, type) || !read_u16(20, version) ||
        !read_u64(32, header_.phoff) || !read_u64(40, header_.shoff) ||
        !read_u16(52, ehsize) || !read_u16(54, header_.phentsize) ||
        !read_u16(56, header_.phnum) || !read_u16(58, shentsize) ||
        !read_u16(60, shnum)) {
      return fail(ErrorCode::kFileTooSmall, 0,
                  "truncated ELF64 header fields");
    }
    if (version != kElfVersionCurrent) {
      return fail(ErrorCode::kUnsupportedElfVersion, 20,
                  "unsupported ELF version");
    }
    if (type != kEtExec && type != kEtDyn) {
      return fail(ErrorCode::kUnsupportedElfType, 16,
                  "image is neither ET_EXEC nor ET_DYN");
    }
    if (ehsize != kElfHeaderSize) {
      return fail(ErrorCode::kBadProgramHeader, 52,
                  "unexpected ELF header size");
    }
    if (header_.phnum == 0) {
      return fail(ErrorCode::kNoLoadSegments, 56,
                  "image has no program headers");
    }
    if (header_.phnum == std::numeric_limits<std::uint16_t>::max()) {
      return fail(ErrorCode::kBadProgramHeader, 56,
                  "extended program-header numbering is not supported");
    }
    if (header_.phentsize != kProgramHeaderSize) {
      return fail(ErrorCode::kBadProgramHeader, 54,
                  "unexpected program-header entry size");
    }
    header_.shentsize = shentsize;
    header_.shnum = shnum;
    return true;
  }

  bool parse_program_headers() {
    std::uint64_t table_bytes = 0;
    if (!checked_mul(static_cast<std::uint64_t>(header_.phnum),
                     kProgramHeaderSize, table_bytes)) {
      return fail(ErrorCode::kTruncatedProgramHeaderTable, header_.phoff,
                  "program-header table size overflow");
    }
    if (!range_ok(header_.phoff, table_bytes)) {
      return fail(ErrorCode::kTruncatedProgramHeaderTable, header_.phoff,
                  "program-header table is outside the file");
    }

    std::optional<LoadSegment> dynamic_segment;
    for (std::uint16_t index = 0; index < header_.phnum; ++index) {
      const std::uint64_t entry =
          header_.phoff +
          static_cast<std::uint64_t>(index) * kProgramHeaderSize;
      std::uint32_t type = 0;
      std::uint32_t flags = 0;
      std::uint64_t offset = 0;
      std::uint64_t vaddr = 0;
      std::uint64_t filesz = 0;
      std::uint64_t memsz = 0;
      if (!read_u32(entry, type) || !read_u32(entry + 4, flags) ||
          !read_u64(entry + 8, offset) || !read_u64(entry + 16, vaddr) ||
          !read_u64(entry + 32, filesz) || !read_u64(entry + 40, memsz)) {
        return fail(ErrorCode::kTruncatedProgramHeaderTable, entry,
                    "truncated program header");
      }

      if (type == kPtLoad) {
        if (filesz > memsz) {
          return fail(ErrorCode::kBadProgramHeader, entry,
                      "PT_LOAD file size exceeds memory size");
        }
        std::uint64_t offset_end = 0;
        std::uint64_t memory_end = 0;
        if (!checked_add(offset, filesz, offset_end) ||
            !checked_add(vaddr, memsz, memory_end)) {
          return fail(ErrorCode::kLoadSegmentOutOfBounds, entry,
                      "PT_LOAD range overflows");
        }
        if (offset_end > file_size()) {
          return fail(ErrorCode::kLoadSegmentOutOfBounds, entry,
                      "PT_LOAD file range is outside the file");
        }
        loads_.push_back(LoadSegment{vaddr, offset, filesz, memsz, flags});
      } else if (type == kPtDynamic) {
        if (dynamic_segment.has_value()) {
          return fail(ErrorCode::kDuplicateDynamicSegment, entry,
                      "multiple PT_DYNAMIC segments");
        }
        dynamic_segment = LoadSegment{vaddr, offset, filesz, memsz, flags};
      }
    }

    if (loads_.empty()) {
      return fail(ErrorCode::kNoLoadSegments, header_.phoff,
                  "image has no PT_LOAD segments");
    }
    for (std::size_t first = 0; first < loads_.size(); ++first) {
      for (std::size_t second = first + 1; second < loads_.size(); ++second) {
        const LoadSegment& left = loads_[first];
        const LoadSegment& right = loads_[second];
        if (ranges_overlap(left.vaddr, left.memsz, right.vaddr, right.memsz) ||
            ranges_overlap(left.offset, left.filesz, right.offset,
                           right.filesz)) {
          return fail(ErrorCode::kLoadSegmentOverlap, header_.phoff,
                      "PT_LOAD virtual or file ranges overlap");
        }
      }
    }
    if (!dynamic_segment.has_value()) {
      return fail(ErrorCode::kNoDynamicSegment, header_.phoff,
                  "image has no PT_DYNAMIC segment");
    }
    dynamic_segment_ = *dynamic_segment;
    return true;
  }

  bool map_read_only(std::uint64_t va, std::uint64_t size,
                     const char* label, MappedRange& mapped) {
    const LoadSegment* selected = nullptr;
    std::uint64_t selected_end = 0;
    for (const LoadSegment& segment : loads_) {
      std::uint64_t segment_end = 0;
      if (!checked_add(segment.vaddr, segment.filesz, segment_end)) {
        continue;
      }
      if (size == 0) {
        if (va >= segment.vaddr && va <= segment_end) {
          selected = &segment;
          selected_end = segment_end;
          break;
        }
        continue;
      }
      std::uint64_t range_end = 0;
      if (!checked_add(va, size, range_end)) {
        return fail(ErrorCode::kUnmappedAddress, va,
                    std::string(label) + " range overflows");
      }
      if (va >= segment.vaddr && range_end <= segment_end) {
        selected = &segment;
        selected_end = segment_end;
        break;
      }
    }
    if (selected == nullptr) {
      return fail(ErrorCode::kUnmappedAddress, va,
                  std::string(label) +
                      " is not fully backed by one PT_LOAD segment");
    }
    if ((selected->flags & kPfRead) == 0 ||
        (selected->flags & kPfWrite) != 0) {
      return fail(ErrorCode::kTableNotReadOnly, va,
                  std::string(label) + " is not in a read-only PT_LOAD segment");
    }
    mapped.va = va;
    mapped.file_offset = selected->offset + (va - selected->vaddr);
    mapped.size = size;
    mapped.bytes_to_segment_end = selected_end - va;
    return true;
  }

  bool set_dynamic_tag(bool& seen, std::uint64_t& destination,
                       std::uint64_t payload, const char* name,
                       std::uint64_t entry_offset) {
    if (seen) {
      return fail(ErrorCode::kDuplicateDynamicTag, entry_offset,
                  std::string("duplicate ") + name + " tag");
    }
    seen = true;
    destination = payload;
    return true;
  }

  bool parse_dynamic() {
    if (dynamic_segment_.filesz < kDynamicEntrySize ||
        dynamic_segment_.filesz % kDynamicEntrySize != 0) {
      return fail(ErrorCode::kBadDynamicSegment, dynamic_segment_.offset,
                  "PT_DYNAMIC size is not a positive multiple of 16");
    }
    if (!range_ok(dynamic_segment_.offset, dynamic_segment_.filesz)) {
      return fail(ErrorCode::kBadDynamicSegment, dynamic_segment_.offset,
                  "PT_DYNAMIC is outside the file");
    }

    const std::uint64_t count = dynamic_segment_.filesz / kDynamicEntrySize;
    bool terminated = false;
    for (std::uint64_t index = 0; index < count; ++index) {
      const std::uint64_t entry =
          dynamic_segment_.offset + index * kDynamicEntrySize;
      std::uint64_t tag = 0;
      std::uint64_t payload = 0;
      if (!read_u64(entry, tag) || !read_u64(entry + 8, payload)) {
        return fail(ErrorCode::kBadDynamicSegment, entry,
                    "truncated dynamic entry");
      }
      if (tag == kDtNull) {
        terminated = true;
        break;
      }
      if (tag == kDtSymtab) {
        if (!set_dynamic_tag(dynamic_.has_symtab, dynamic_.symtab, payload,
                             "DT_SYMTAB", entry)) {
          return false;
        }
      } else if (tag == kDtSyment) {
        if (!set_dynamic_tag(dynamic_.has_syment, dynamic_.syment, payload,
                             "DT_SYMENT", entry)) {
          return false;
        }
      } else if (tag == kDtStrtab) {
        if (!set_dynamic_tag(dynamic_.has_strtab, dynamic_.strtab, payload,
                             "DT_STRTAB", entry)) {
          return false;
        }
      } else if (tag == kDtStrsz) {
        if (!set_dynamic_tag(dynamic_.has_strsz, dynamic_.strsz, payload,
                             "DT_STRSZ", entry)) {
          return false;
        }
      } else if (tag == kDtHash) {
        if (!set_dynamic_tag(dynamic_.has_hash, dynamic_.hash, payload,
                             "DT_HASH", entry)) {
          return false;
        }
      } else if (tag == kDtGnuHash) {
        if (!set_dynamic_tag(dynamic_.has_gnu_hash, dynamic_.gnu_hash,
                             payload, "DT_GNU_HASH", entry)) {
          return false;
        }
      } else if (tag == kDtVersym) {
        if (!set_dynamic_tag(dynamic_.has_versym, dynamic_.versym, payload,
                             "DT_VERSYM", entry)) {
          return false;
        }
      }
    }
    if (!terminated) {
      return fail(ErrorCode::kUnterminatedDynamicSegment,
                  dynamic_segment_.offset,
                  "PT_DYNAMIC has no DT_NULL terminator");
    }
    if (!dynamic_.has_symtab) {
      return fail(ErrorCode::kMissingDynamicTag, dynamic_segment_.offset,
                  "missing DT_SYMTAB");
    }
    if (!dynamic_.has_syment) {
      return fail(ErrorCode::kMissingDynamicTag, dynamic_segment_.offset,
                  "missing DT_SYMENT");
    }
    if (dynamic_.syment != kSymbolSize) {
      return fail(ErrorCode::kBadSymbolEntrySize, dynamic_segment_.offset,
                  "DT_SYMENT must be 24");
    }
    if (!dynamic_.has_strtab) {
      return fail(ErrorCode::kMissingDynamicTag, dynamic_segment_.offset,
                  "missing DT_STRTAB");
    }
    if (!dynamic_.has_strsz) {
      return fail(ErrorCode::kMissingDynamicTag, dynamic_segment_.offset,
                  "missing DT_STRSZ");
    }
    if (dynamic_.strsz == 0) {
      return fail(ErrorCode::kBadDynamicSegment, dynamic_segment_.offset,
                  "DT_STRSZ must be nonzero");
    }
    if (options_.require_gnu_hash && !dynamic_.has_gnu_hash) {
      return fail(ErrorCode::kMissingDynamicTag, dynamic_segment_.offset,
                  "missing DT_GNU_HASH");
    }
    if (options_.require_sysv_hash && !dynamic_.has_hash) {
      return fail(ErrorCode::kMissingDynamicTag, dynamic_segment_.offset,
                  "missing DT_HASH");
    }
    return true;
  }

  bool parse_sysv_hash() {
    if (!dynamic_.has_hash) {
      return true;
    }
    MappedRange header;
    if (!map_read_only(dynamic_.hash, 8, "DT_HASH header", header)) {
      return false;
    }
    std::uint32_t nbucket = 0;
    std::uint32_t nchain = 0;
    if (!read_u32(header.file_offset, nbucket) ||
        !read_u32(header.file_offset + 4, nchain)) {
      return fail(ErrorCode::kBadSysvHashTable, header.file_offset,
                  "truncated DT_HASH header");
    }
    if (nbucket == 0 || nchain == 0) {
      return fail(ErrorCode::kBadSysvHashTable, header.file_offset,
                  "DT_HASH requires at least one bucket and one chain entry");
    }
    std::uint64_t bucket_bytes = 0;
    std::uint64_t chain_bytes = 0;
    std::uint64_t total_bytes = 0;
    if (!checked_mul(static_cast<std::uint64_t>(nbucket), 4, bucket_bytes) ||
        !checked_mul(static_cast<std::uint64_t>(nchain), 4, chain_bytes) ||
        !checked_add(8, bucket_bytes, total_bytes) ||
        !checked_add(total_bytes, chain_bytes, total_bytes)) {
      return fail(ErrorCode::kBadSysvHashTable, header.file_offset,
                  "DT_HASH size overflow");
    }
    MappedRange table;
    if (!map_read_only(dynamic_.hash, total_bytes, "DT_HASH", table)) {
      return false;
    }
    sysv_ = SysvInfo{table.file_offset, table.file_offset + 8,
                     table.file_offset + 8 + bucket_bytes, nbucket, nchain};
    report_.has_sysv_hash = true;
    report_.sysv_bucket_count = nbucket;
    return true;
  }

  bool parse_gnu_header() {
    if (!dynamic_.has_gnu_hash) {
      return true;
    }
    MappedRange header;
    if (!map_read_only(dynamic_.gnu_hash, 16, "DT_GNU_HASH header", header)) {
      return false;
    }
    GnuInfo info;
    info.va = dynamic_.gnu_hash;
    info.file_offset = header.file_offset;
    if (!read_u32(header.file_offset, info.nbuckets) ||
        !read_u32(header.file_offset + 4, info.symoffset) ||
        !read_u32(header.file_offset + 8, info.bloom_size) ||
        !read_u32(header.file_offset + 12, info.bloom_shift)) {
      return fail(ErrorCode::kBadGnuHashHeader, header.file_offset,
                  "truncated DT_GNU_HASH header");
    }
    if (info.nbuckets == 0) {
      return fail(ErrorCode::kBadGnuHashHeader, header.file_offset,
                  "DT_GNU_HASH nbuckets must be nonzero");
    }
    if (info.bloom_size == 0 ||
        (info.bloom_size & (info.bloom_size - 1U)) != 0) {
      return fail(ErrorCode::kBadBloomSize, header.file_offset + 8,
                  "DT_GNU_HASH bloom_size must be a power of two");
    }
    if (info.bloom_shift >= 64) {
      return fail(ErrorCode::kBadBloomShift, header.file_offset + 12,
                  "DT_GNU_HASH bloom_shift must be less than 64");
    }

    std::uint64_t bloom_bytes = 0;
    if (!checked_mul(static_cast<std::uint64_t>(info.bloom_size), 8,
                     bloom_bytes)) {
      return fail(ErrorCode::kBadGnuHashHeader, header.file_offset + 8,
                  "bloom filter size overflow");
    }
    std::uint64_t bloom_va = 0;
    std::uint64_t buckets_va = 0;
    std::uint64_t chains_va = 0;
    std::uint64_t bucket_bytes = 0;
    if (!checked_add(info.va, 16, bloom_va) ||
        !checked_add(bloom_va, bloom_bytes, buckets_va) ||
        !checked_mul(static_cast<std::uint64_t>(info.nbuckets), 4,
                     bucket_bytes) ||
        !checked_add(buckets_va, bucket_bytes, chains_va)) {
      return fail(ErrorCode::kBadGnuHashHeader, header.file_offset,
                  "DT_GNU_HASH table layout overflow");
    }
    MappedRange bloom;
    MappedRange buckets;
    if (!map_read_only(bloom_va, bloom_bytes, "DT_GNU_HASH bloom filter",
                       bloom) ||
        !map_read_only(buckets_va, bucket_bytes, "DT_GNU_HASH buckets",
                       buckets)) {
      return false;
    }
    info.bloom_offset = bloom.file_offset;
    info.buckets_offset = buckets.file_offset;
    info.chains_va = chains_va;
    info.chains_offset = buckets.file_offset + bucket_bytes;
    gnu_ = info;
    report_.gnu_symoffset = info.symoffset;
    report_.gnu_bucket_count = info.nbuckets;
    return true;
  }

  bool read_section_dynsym_count(std::uint64_t symtab_va, bool& found,
                                 std::uint64_t& count) {
    found = false;
    count = 0;
    if (header_.shoff == 0 && header_.shnum == 0) {
      return true;
    }
    if (header_.shoff == 0 || header_.shnum == 0 ||
        header_.shentsize != kSectionHeaderSize) {
      return fail(ErrorCode::kBadSectionHeaderTable, header_.shoff,
                  "section-header table metadata is malformed");
    }

    std::uint64_t section_count = header_.shnum;
    if (section_count == std::numeric_limits<std::uint16_t>::max()) {
      std::uint64_t extended_count = 0;
      if (!range_ok(header_.shoff, kSectionHeaderSize) ||
          !read_u64(header_.shoff + 32, extended_count) ||
          extended_count == 0) {
        return fail(ErrorCode::kBadSectionHeaderTable, header_.shoff,
                    "invalid extended section count");
      }
      section_count = extended_count;
    }

    std::uint64_t table_bytes = 0;
    if (!checked_mul(section_count, kSectionHeaderSize, table_bytes) ||
        !range_ok(header_.shoff, table_bytes)) {
      return fail(ErrorCode::kBadSectionHeaderTable, header_.shoff,
                  "section-header table is outside the file");
    }
    for (std::uint64_t index = 0; index < section_count; ++index) {
      const std::uint64_t entry =
          header_.shoff + index * kSectionHeaderSize;
      std::uint32_t type = 0;
      std::uint64_t address = 0;
      std::uint64_t size = 0;
      std::uint64_t entsize = 0;
      if (!read_u32(entry + 4, type) || !read_u64(entry + 16, address) ||
          !read_u64(entry + 32, size) || !read_u64(entry + 56, entsize)) {
        return fail(ErrorCode::kBadSectionHeaderTable, entry,
                    "truncated section header");
      }
      if (type != kShtDynsym || address != symtab_va) {
        continue;
      }
      if (found) {
        return fail(ErrorCode::kBadSymbolTable, entry,
                    "multiple SHT_DYNSYM sections describe DT_SYMTAB");
      }
      if (entsize != kSymbolSize || size == 0 || size % kSymbolSize != 0) {
        return fail(ErrorCode::kBadSymbolTable, entry,
                    "SHT_DYNSYM has an invalid size or entry size");
      }
      const std::uint64_t derived = size / kSymbolSize;
      if (derived > std::numeric_limits<std::uint32_t>::max()) {
        return fail(ErrorCode::kBadSymbolTable, entry,
                    "SHT_DYNSYM symbol count exceeds hash index range");
      }
      found = true;
      count = derived;
    }
    return true;
  }

  bool infer_gnu_symbol_count(std::uint64_t& count) {
    if (!gnu_.has_value()) {
      return fail(ErrorCode::kSymbolCountUnavailable, dynamic_segment_.offset,
                  "symbol count needs DT_HASH, SHT_DYNSYM, or DT_GNU_HASH");
    }
    const GnuInfo& info = *gnu_;
    std::uint32_t previous_bucket = 0;
    bool has_chain = false;
    for (std::uint32_t bucket = 0; bucket < info.nbuckets; ++bucket) {
      std::uint32_t head = 0;
      if (!read_u32(info.buckets_offset +
                        static_cast<std::uint64_t>(bucket) * 4,
                    head)) {
        return fail(ErrorCode::kBadGnuBucket, info.buckets_offset,
                    "truncated DT_GNU_HASH bucket array");
      }
      if (head == 0) {
        continue;
      }
      has_chain = true;
      if (head < info.symoffset) {
        return fail(ErrorCode::kBadGnuBucket,
                    info.buckets_offset +
                        static_cast<std::uint64_t>(bucket) * 4,
                    "DT_GNU_HASH bucket points before symoffset");
      }
      if (previous_bucket != 0 && head < previous_bucket) {
        return fail(ErrorCode::kBadGnuBucketOrder,
                    info.buckets_offset +
                        static_cast<std::uint64_t>(bucket) * 4,
                    "DT_GNU_HASH bucket heads are not monotonic");
      }
      previous_bucket = head;
    }
    if (!has_chain) {
      count = info.symoffset;
      report_.symbol_count_inferred = true;
      return true;
    }

    MappedRange chains;
    if (!map_read_only(info.chains_va, 4, "DT_GNU_HASH chains", chains)) {
      return false;
    }
    const std::uint64_t capacity = chains.bytes_to_segment_end / 4;
    std::uint64_t inferred = info.symoffset;
    for (std::uint32_t bucket = 0; bucket < info.nbuckets; ++bucket) {
      std::uint32_t index = 0;
      if (!read_u32(info.buckets_offset +
                        static_cast<std::uint64_t>(bucket) * 4,
                    index) ||
          index == 0) {
        continue;
      }
      for (;;) {
        if (index < info.symoffset) {
          return fail(ErrorCode::kBadGnuChain, info.chains_offset,
                      "DT_GNU_HASH chain enters local-symbol range");
        }
        const std::uint64_t relative =
            static_cast<std::uint64_t>(index - info.symoffset);
        if (relative >= capacity) {
          return fail(ErrorCode::kBadGnuChain, info.chains_offset,
                      "DT_GNU_HASH chain extends past the readable segment");
        }
        std::uint32_t chain_value = 0;
        if (!read_u32(info.chains_offset + relative * 4, chain_value)) {
          return fail(ErrorCode::kBadGnuChain, info.chains_offset,
                      "truncated DT_GNU_HASH chain");
        }
        if ((chain_value & 1U) != 0) {
          const std::uint64_t end =
              static_cast<std::uint64_t>(index) + 1U;
          if (end > inferred) {
            inferred = end;
          }
          break;
        }
        if (index == std::numeric_limits<std::uint32_t>::max()) {
          return fail(ErrorCode::kBadGnuChain, info.chains_offset,
                      "DT_GNU_HASH chain index overflows");
        }
        ++index;
      }
    }
    count = inferred;
    report_.symbol_count_inferred = true;
    return true;
  }

  bool resolve_symbol_count() {
    std::optional<std::uint64_t> authoritative;
    if (sysv_.has_value()) {
      authoritative = sysv_->nchain;
    }

    bool section_found = false;
    std::uint64_t section_count = 0;
    if (!read_section_dynsym_count(dynamic_.symtab, section_found,
                                   section_count)) {
      return false;
    }
    if (section_found) {
      if (authoritative.has_value() &&
          *authoritative != section_count) {
        return fail(ErrorCode::kSymbolCountMismatch, dynamic_.symtab,
                    "DT_HASH nchain does not match SHT_DYNSYM size");
      }
      authoritative = section_count;
    }

    std::uint64_t count = 0;
    if (authoritative.has_value()) {
      count = *authoritative;
    } else {
      if (options_.require_authoritative_symbol_count) {
        return fail(ErrorCode::kSymbolCountUnavailable, dynamic_.symtab,
                    "no DT_HASH or SHT_DYNSYM symbol count is available");
      }
      if (!infer_gnu_symbol_count(count)) {
        return false;
      }
    }
    if (count == 0 || count > std::numeric_limits<std::uint32_t>::max()) {
      return fail(ErrorCode::kBadSymbolTable, dynamic_.symtab,
                  "dynamic symbol count is zero or exceeds 32-bit hash range");
    }
    if (gnu_.has_value() && count < gnu_->symoffset) {
      return fail(ErrorCode::kSymbolCountMismatch, dynamic_.gnu_hash,
                  "DT_GNU_HASH symoffset exceeds the symbol count");
    }
    nsyms_ = count;
    report_.symbol_count = nsyms_;
    return true;
  }

  bool finish_gnu_mapping() {
    if (!gnu_.has_value()) {
      return true;
    }
    GnuInfo& info = *gnu_;
    std::uint64_t bloom_bytes = 0;
    std::uint64_t bucket_bytes = 0;
    std::uint64_t chain_bytes = 0;
    std::uint64_t total = 16;
    std::uint64_t chains_va = info.chains_va;
    if (!checked_mul(static_cast<std::uint64_t>(info.bloom_size), 8,
                     bloom_bytes) ||
        !checked_mul(static_cast<std::uint64_t>(info.nbuckets), 4,
                     bucket_bytes) ||
        !checked_mul(nsyms_ - info.symoffset, 4, chain_bytes) ||
        !checked_add(total, bloom_bytes, total) ||
        !checked_add(total, bucket_bytes, total) ||
        !checked_add(total, chain_bytes, total)) {
      return fail(ErrorCode::kBadGnuHashHeader, info.va,
                  "DT_GNU_HASH table size overflow");
    }
    MappedRange table;
    if (!map_read_only(info.va, total, "DT_GNU_HASH", table)) {
      return false;
    }
    info.file_offset = table.file_offset;
    info.bloom_offset = table.file_offset + 16;
    info.buckets_offset = info.bloom_offset + bloom_bytes;
    info.chains_offset = info.buckets_offset + bucket_bytes;
    info.chains_va = chains_va;
    return true;
  }

  static bool is_exported(const SymbolInfo& symbol,
                          const std::string& name) {
    if (symbol.name == 0 || name.empty() || symbol.shndx == 0) {
      return false;
    }
    const std::uint32_t binding =
        static_cast<std::uint32_t>(symbol.info >> 4U);
    const std::uint32_t visibility =
        static_cast<std::uint32_t>(symbol.other & 0x3U);
    if (binding != kStbGlobal && binding != kStbWeak &&
        binding != kStbGnuUnique) {
      return false;
    }
    return visibility == kStvDefault || visibility == kStvProtected;
  }

  bool load_symbols() {
    std::uint64_t symbol_bytes = 0;
    if (!checked_mul(nsyms_, kSymbolSize, symbol_bytes)) {
      return fail(ErrorCode::kBadSymbolTable, dynamic_.symtab,
                  "symbol table size overflow");
    }
    MappedRange symbols;
    MappedRange strings;
    if (!map_read_only(dynamic_.symtab, symbol_bytes, "DT_SYMTAB", symbols) ||
        !map_read_only(dynamic_.strtab, dynamic_.strsz, "DT_STRTAB", strings)) {
      return false;
    }
    if (nsyms_ > std::numeric_limits<std::size_t>::max()) {
      return fail(ErrorCode::kBadSymbolTable, symbols.file_offset,
                  "symbol count does not fit address space");
    }

    const std::size_t count = static_cast<std::size_t>(nsyms_);
    symbols_.clear();
    names_.clear();
    exported_.clear();
    symbols_.reserve(count);
    names_.reserve(count);
    exported_.reserve(count);

    for (std::size_t index = 0; index < count; ++index) {
      const std::uint64_t entry =
          symbols.file_offset + static_cast<std::uint64_t>(index) * kSymbolSize;
      SymbolInfo symbol;
      std::uint8_t binding_visibility = 0;
      if (!read_u32(entry, symbol.name) ||
          !read_u8(entry + 4, binding_visibility) ||
          !read_u8(entry + 5, symbol.other) ||
          !read_u16(entry + 6, symbol.shndx)) {
        return fail(ErrorCode::kBadSymbolTable, entry,
                    "truncated Elf64_Sym entry");
      }
      symbol.info = binding_visibility;
      if (static_cast<std::uint64_t>(symbol.name) >= dynamic_.strsz) {
        return fail(ErrorCode::kStringOutOfBounds, entry,
                    "st_name is outside DT_STRSZ");
      }
      const std::uint64_t remaining =
          dynamic_.strsz - static_cast<std::uint64_t>(symbol.name);
      if (remaining == 0) {
        return fail(ErrorCode::kStringNotTerminated, entry,
                    "st_name starts at the end of DT_STRTAB");
      }
      const std::uint64_t string_start =
          strings.file_offset + static_cast<std::uint64_t>(symbol.name);
      const std::size_t string_index =
          static_cast<std::size_t>(string_start);
      std::size_t length = 0;
      bool terminated = false;
      for (; static_cast<std::uint64_t>(length) < remaining; ++length) {
        if (data_[string_index + length] == 0) {
          terminated = true;
          break;
        }
      }
      if (!terminated) {
        return fail(ErrorCode::kStringNotTerminated, entry,
                    "symbol name is not NUL-terminated within DT_STRSZ");
      }
      std::string name(
          reinterpret_cast<const char*>(data_ + string_index), length);
      const bool exported = is_exported(symbol, name);
      symbols_.push_back(symbol);
      names_.push_back(std::move(name));
      exported_.push_back(exported ? 1U : 0U);
    }

    if (gnu_.has_value()) {
      for (std::uint64_t index = 0; index < gnu_->symoffset; ++index) {
        const std::size_t symbol_index = static_cast<std::size_t>(index);
        if (exported_[symbol_index] != 0) {
          return fail(
              ErrorCode::kHiddenExportBeforeSymoffset,
              symbols.file_offset + index * kSymbolSize,
              "defined global symbol is hidden below DT_GNU_HASH symoffset");
        }
      }
    }
    return true;
  }

  static std::uint32_t djb_hash(const std::string& name) {
    std::uint32_t hash = 5381U;
    for (const char character : name) {
      hash = hash * 33U +
             static_cast<std::uint32_t>(static_cast<unsigned char>(character));
    }
    return hash;
  }

  bool check_bloom(const GnuInfo& info, std::uint32_t hash) {
    const std::uint32_t word_index = (hash / 64U) % info.bloom_size;
    const std::uint32_t first_bit = hash % 64U;
    const std::uint32_t second_bit = (hash >> info.bloom_shift) % 64U;
    std::uint64_t word = 0;
    if (!read_u64(info.bloom_offset +
                      static_cast<std::uint64_t>(word_index) * 8,
                  word)) {
      return fail(ErrorCode::kBadGnuHashHeader, info.bloom_offset,
                  "truncated DT_GNU_HASH bloom filter");
    }
    const std::uint64_t first_mask =
        std::uint64_t{1} << static_cast<unsigned int>(first_bit);
    const std::uint64_t second_mask =
        std::uint64_t{1} << static_cast<unsigned int>(second_bit);
    if ((word & first_mask) == 0 || (word & second_mask) == 0) {
      return fail(ErrorCode::kBloomMismatch, info.bloom_offset,
                  "DT_GNU_HASH bloom filter omits a hashed symbol");
    }
    return true;
  }

  bool audit_gnu_hash() {
    if (!gnu_.has_value()) {
      return true;
    }
    const GnuInfo& info = *gnu_;
    std::uint32_t previous_bucket = 0;
    for (std::uint32_t bucket = 0; bucket < info.nbuckets; ++bucket) {
      std::uint32_t head = 0;
      const std::uint64_t bucket_offset =
          info.buckets_offset + static_cast<std::uint64_t>(bucket) * 4;
      if (!read_u32(bucket_offset, head)) {
        return fail(ErrorCode::kBadGnuBucket, bucket_offset,
                    "truncated DT_GNU_HASH bucket array");
      }
      if (head == 0) {
        continue;
      }
      if (head < info.symoffset || head >= nsyms_) {
        return fail(ErrorCode::kBadGnuBucket, bucket_offset,
                    "DT_GNU_HASH bucket points outside exported symbols");
      }
      if (previous_bucket != 0 && head < previous_bucket) {
        return fail(ErrorCode::kBadGnuBucketOrder, bucket_offset,
                    "DT_GNU_HASH bucket heads are not monotonic");
      }
      previous_bucket = head;
    }

    if (nsyms_ > std::numeric_limits<std::size_t>::max()) {
      return fail(ErrorCode::kGnuCoverage, info.va,
                  "symbol count does not fit address space");
    }
    std::vector<std::uint8_t> covered(static_cast<std::size_t>(nsyms_), 0);
    for (std::uint32_t bucket = 0; bucket < info.nbuckets; ++bucket) {
      std::uint32_t index = 0;
      if (!read_u32(info.buckets_offset +
                        static_cast<std::uint64_t>(bucket) * 4,
                    index) ||
          index == 0) {
        continue;
      }
      for (;;) {
        if (index < info.symoffset || index >= nsyms_) {
          return fail(ErrorCode::kBadGnuChain, info.chains_offset,
                      "DT_GNU_HASH chain index is outside symbol range");
        }
        const std::size_t symbol_index = static_cast<std::size_t>(index);
        if (covered[symbol_index] != 0) {
          return fail(ErrorCode::kBadGnuChain, info.chains_offset,
                      "DT_GNU_HASH chains overlap or form a cycle");
        }
        covered[symbol_index] = 1;
        const std::uint64_t relative =
            static_cast<std::uint64_t>(index - info.symoffset);
        std::uint32_t chain_value = 0;
        if (!read_u32(info.chains_offset + relative * 4, chain_value)) {
          return fail(ErrorCode::kBadGnuChain, info.chains_offset,
                      "truncated DT_GNU_HASH chain");
        }
        const std::uint32_t hash = djb_hash(names_[symbol_index]);
        if (hash % info.nbuckets != bucket) {
          return fail(ErrorCode::kGnuHashMismatch,
                      info.chains_offset + relative * 4,
                      "symbol DJB hash selects a different GNU bucket");
        }
        if ((chain_value & ~1U) != (hash & ~1U)) {
          return fail(ErrorCode::kGnuHashMismatch,
                      info.chains_offset + relative * 4,
                      "DT_GNU_HASH chain hash does not match symbol name");
        }
        if (!check_bloom(info, hash)) {
          return false;
        }
        if ((chain_value & 1U) != 0) {
          break;
        }
        if (index == std::numeric_limits<std::uint32_t>::max()) {
          return fail(ErrorCode::kBadGnuChain, info.chains_offset,
                      "DT_GNU_HASH chain index overflows");
        }
        ++index;
      }
    }

    for (std::uint64_t index = info.symoffset; index < nsyms_; ++index) {
      if (covered[static_cast<std::size_t>(index)] == 0) {
        return fail(ErrorCode::kGnuCoverage, info.chains_offset,
                    "DT_GNU_HASH does not cover every symbol at or above "
                    "symoffset");
      }
    }
    for (std::uint64_t index = info.symoffset; index < nsyms_; ++index) {
      const std::size_t symbol_index = static_cast<std::size_t>(index);
      if (exported_[symbol_index] != 0) {
        report_.gnu_lookup_exports.push_back(names_[symbol_index]);
      }
    }
    sort_unique(report_.gnu_lookup_exports);
    return true;
  }

  bool audit_sysv_hash() {
    if (!sysv_.has_value()) {
      return true;
    }
    const SysvInfo& info = *sysv_;
    if (static_cast<std::uint64_t>(info.nchain) != nsyms_) {
      return fail(ErrorCode::kSymbolCountMismatch, info.file_offset,
                  "DT_HASH nchain does not match the symbol count");
    }

    for (std::uint32_t bucket = 0; bucket < info.nbucket; ++bucket) {
      std::uint32_t head = 0;
      const std::uint64_t offset =
          info.buckets_offset + static_cast<std::uint64_t>(bucket) * 4;
      if (!read_u32(offset, head)) {
        return fail(ErrorCode::kBadSysvHashTable, offset,
                    "truncated DT_HASH bucket array");
      }
      if (head >= info.nchain) {
        return fail(ErrorCode::kSysvChainOutOfBounds, offset,
                    "DT_HASH bucket head is outside nchain");
      }
    }
    for (std::uint32_t index = 0; index < info.nchain; ++index) {
      std::uint32_t next = 0;
      const std::uint64_t offset =
          info.chains_offset + static_cast<std::uint64_t>(index) * 4;
      if (!read_u32(offset, next)) {
        return fail(ErrorCode::kBadSysvHashTable, offset,
                    "truncated DT_HASH chain array");
      }
      if (next >= info.nchain) {
        return fail(ErrorCode::kSysvChainOutOfBounds, offset,
                    "DT_HASH chain entry is outside nchain");
      }
    }

    std::vector<std::uint8_t> visited(static_cast<std::size_t>(nsyms_), 0);
    for (std::uint32_t bucket = 0; bucket < info.nbucket; ++bucket) {
      std::uint32_t index = 0;
      if (!read_u32(info.buckets_offset +
                        static_cast<std::uint64_t>(bucket) * 4,
                    index)) {
        return fail(ErrorCode::kBadSysvHashTable, info.buckets_offset,
                    "truncated DT_HASH bucket array");
      }
      while (index != 0) {
        if (index >= info.nchain) {
          return fail(ErrorCode::kSysvChainOutOfBounds,
                      info.chains_offset +
                          static_cast<std::uint64_t>(index) * 4,
                      "DT_HASH traversal escaped nchain");
        }
        const std::size_t symbol_index = static_cast<std::size_t>(index);
        if (visited[symbol_index] != 0) {
          return fail(ErrorCode::kSysvChainCycle,
                      info.chains_offset +
                          static_cast<std::uint64_t>(index) * 4,
                      "DT_HASH chain loop or cross-bucket merge detected");
        }
        visited[symbol_index] = 1;
        const std::uint32_t hash = djb_hash(names_[symbol_index]);
        if (hash % info.nbucket != bucket) {
          return fail(ErrorCode::kSysvHashMismatch,
                      info.chains_offset +
                          static_cast<std::uint64_t>(index) * 4,
                      "symbol DJB hash selects a different SysV bucket");
        }
        if (exported_[symbol_index] != 0) {
          report_.sysv_lookup_exports.push_back(names_[symbol_index]);
        }
        if (!read_u32(info.chains_offset +
                          static_cast<std::uint64_t>(index) * 4,
                      index)) {
          return fail(ErrorCode::kBadSysvHashTable, info.chains_offset,
                      "truncated DT_HASH chain array");
        }
      }
    }
    sort_unique(report_.sysv_lookup_exports);
    return true;
  }

  static void sort_unique(std::vector<std::string>& values) {
    std::sort(values.begin(), values.end());
    values.erase(std::unique(values.begin(), values.end()), values.end());
  }

  bool cross_check_hashes() {
    if (!sysv_.has_value() || !gnu_.has_value()) {
      return true;
    }
    if (report_.gnu_lookup_exports != report_.sysv_lookup_exports) {
      return fail(ErrorCode::kHashViewMismatch, dynamic_.gnu_hash,
                  "DT_GNU_HASH and DT_HASH expose different lookupable "
                  "global export sets");
    }
    return true;
  }

  bool audit_versym() {
    if (!dynamic_.has_versym) {
      return true;
    }
    report_.has_versym = true;
    std::uint64_t bytes = 0;
    if (!checked_mul(nsyms_, 2, bytes)) {
      return fail(ErrorCode::kBadVersionSymbolTable, dynamic_.versym,
                  "DT_VERSYM size overflow");
    }
    MappedRange table;
    if (!map_read_only(dynamic_.versym, bytes, "DT_VERSYM", table)) {
      return false;
    }
    (void)table;
    return true;
  }

  const std::uint8_t* data_{nullptr};
  std::size_t size_{0};
  AuditOptions options_{};
  AuditReport report_{};
  HeaderInfo header_{};
  std::vector<LoadSegment> loads_;
  LoadSegment dynamic_segment_{};
  DynamicInfo dynamic_{};
  std::optional<SysvInfo> sysv_;
  std::optional<GnuInfo> gnu_;
  std::uint64_t nsyms_{0};
  std::vector<SymbolInfo> symbols_;
  std::vector<std::string> names_;
  std::vector<std::uint8_t> exported_;
};

}  // namespace

const char* error_code_name(ErrorCode code) noexcept {
  switch (code) {
    case ErrorCode::kFileTooSmall:
      return "kFileTooSmall";
    case ErrorCode::kBadElfMagic:
      return "kBadElfMagic";
    case ErrorCode::kUnsupportedElfClass:
      return "kUnsupportedElfClass";
    case ErrorCode::kUnsupportedElfEncoding:
      return "kUnsupportedElfEncoding";
    case ErrorCode::kUnsupportedElfVersion:
      return "kUnsupportedElfVersion";
    case ErrorCode::kUnsupportedElfType:
      return "kUnsupportedElfType";
    case ErrorCode::kTruncatedProgramHeaderTable:
      return "kTruncatedProgramHeaderTable";
    case ErrorCode::kBadProgramHeader:
      return "kBadProgramHeader";
    case ErrorCode::kNoLoadSegments:
      return "kNoLoadSegments";
    case ErrorCode::kLoadSegmentOutOfBounds:
      return "kLoadSegmentOutOfBounds";
    case ErrorCode::kLoadSegmentOverlap:
      return "kLoadSegmentOverlap";
    case ErrorCode::kNoDynamicSegment:
      return "kNoDynamicSegment";
    case ErrorCode::kDuplicateDynamicSegment:
      return "kDuplicateDynamicSegment";
    case ErrorCode::kBadDynamicSegment:
      return "kBadDynamicSegment";
    case ErrorCode::kUnterminatedDynamicSegment:
      return "kUnterminatedDynamicSegment";
    case ErrorCode::kDuplicateDynamicTag:
      return "kDuplicateDynamicTag";
    case ErrorCode::kMissingDynamicTag:
      return "kMissingDynamicTag";
    case ErrorCode::kBadSymbolEntrySize:
      return "kBadSymbolEntrySize";
    case ErrorCode::kUnmappedAddress:
      return "kUnmappedAddress";
    case ErrorCode::kTableNotReadOnly:
      return "kTableNotReadOnly";
    case ErrorCode::kSymbolCountUnavailable:
      return "kSymbolCountUnavailable";
    case ErrorCode::kSymbolCountMismatch:
      return "kSymbolCountMismatch";
    case ErrorCode::kBadSectionHeaderTable:
      return "kBadSectionHeaderTable";
    case ErrorCode::kBadSymbolTable:
      return "kBadSymbolTable";
    case ErrorCode::kStringOutOfBounds:
      return "kStringOutOfBounds";
    case ErrorCode::kStringNotTerminated:
      return "kStringNotTerminated";
    case ErrorCode::kBadSysvHashTable:
      return "kBadSysvHashTable";
    case ErrorCode::kSysvChainOutOfBounds:
      return "kSysvChainOutOfBounds";
    case ErrorCode::kSysvChainCycle:
      return "kSysvChainCycle";
    case ErrorCode::kSysvHashMismatch:
      return "kSysvHashMismatch";
    case ErrorCode::kBadGnuHashHeader:
      return "kBadGnuHashHeader";
    case ErrorCode::kBadBloomSize:
      return "kBadBloomSize";
    case ErrorCode::kBadBloomShift:
      return "kBadBloomShift";
    case ErrorCode::kBadGnuBucket:
      return "kBadGnuBucket";
    case ErrorCode::kBadGnuBucketOrder:
      return "kBadGnuBucketOrder";
    case ErrorCode::kBadGnuChain:
      return "kBadGnuChain";
    case ErrorCode::kBloomMismatch:
      return "kBloomMismatch";
    case ErrorCode::kGnuHashMismatch:
      return "kGnuHashMismatch";
    case ErrorCode::kGnuCoverage:
      return "kGnuCoverage";
    case ErrorCode::kHiddenExportBeforeSymoffset:
      return "kHiddenExportBeforeSymoffset";
    case ErrorCode::kHashViewMismatch:
      return "kHashViewMismatch";
    case ErrorCode::kBadVersionSymbolTable:
      return "kBadVersionSymbolTable";
  }
  return "kUnknownError";
}

AuditReport audit_elf64(const std::uint8_t* data, std::size_t size,
                        const AuditOptions& options) {
  Parser parser(data, size);
  return parser.run(options);
}

}  // namespace elf_audit
