#include "macho_audit/macho_audit.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <limits>

namespace macho_audit {
namespace {

// ---- Mach-O on-disk constants ----------------------------------------------

constexpr uint32_t MH_MAGIC_64 = 0xfeedfacfu;
constexpr uint32_t MH_CIGAM_64 = 0xcffaedfeu;
constexpr uint32_t FAT_MAGIC = 0xcafebabeu;
constexpr uint32_t FAT_CIGAM = 0xbebafecau;

constexpr uint32_t LC_SEGMENT_64 = 0x19u;
constexpr uint32_t LC_MAIN = 0x80000028u;
constexpr uint32_t LC_FUNCTION_STARTS = 0x26u;
constexpr uint32_t LC_DATA_IN_CODE = 0x29u;
constexpr uint32_t LC_ENCRYPTION_INFO_64 = 0x2cu;

constexpr uint32_t S_ATTR_PURE_INSTRUCTIONS = 0x80000000u;
constexpr uint32_t S_ATTR_SOME_INSTRUCTIONS = 0x00000400u;
constexpr uint32_t SECTION_TYPE = 0x000000ffu;
constexpr uint32_t S_ZEROFILL = 0x01u;
constexpr uint32_t S_GB_ZEROFILL = 0x0cu;
constexpr uint32_t S_THREAD_LOCAL_ZEROFILL = 0x12u;

constexpr uint32_t VM_PROT_EXECUTE = 0x04u;

constexpr std::size_t HEADER_SIZE_64 = 32u;
constexpr std::size_t SEGMENT_CMD_SIZE_64 = 72u;
constexpr std::size_t SECTION_SIZE_64 = 80u;
constexpr std::size_t LINKEDIT_CMD_SIZE = 16u;
constexpr std::size_t ENCRYPTION_CMD_SIZE_64 = 24u;
constexpr std::size_t MAIN_CMD_SIZE = 24u;
constexpr std::size_t DICE_ENTRY_SIZE = 8u;

constexpr uint8_t ARM64_NOP = 0x1fu;

// ---- Little-endian, bounds-checked readers ---------------------------------

bool in_range(std::size_t size, std::size_t off, std::size_t len) {
  return off <= size && len <= size - off;
}

uint16_t rd16(const uint8_t* p) {
  return static_cast<uint16_t>(
      static_cast<uint16_t>(p[0]) |
      static_cast<uint16_t>(static_cast<uint16_t>(p[1]) << 8));
}

uint32_t rd32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) |
         static_cast<uint32_t>(static_cast<uint32_t>(p[1]) << 8) |
         static_cast<uint32_t>(static_cast<uint32_t>(p[2]) << 16) |
         static_cast<uint32_t>(static_cast<uint32_t>(p[3]) << 24);
}

uint64_t rd64(const uint8_t* p) {
  uint64_t value = 0;
  for (std::size_t i = 0; i < 8u; ++i) {
    value |= static_cast<uint64_t>(p[i]) << (i * 8u);
  }
  return value;
}

bool checked_add(uint64_t a, uint64_t b, uint64_t* out) {
  if (a > std::numeric_limits<uint64_t>::max() - b) {
    return false;
  }
  *out = a + b;
  return true;
}

std::string read_name(const uint8_t* p, std::size_t capacity) {
  std::size_t len = 0;
  while (len < capacity && p[len] != 0) {
    ++len;
  }
  return std::string(reinterpret_cast<const char*>(p), len);
}

struct Interval {
  uint64_t start{0};
  uint64_t end{0};
};

bool intervals_overlap(const Interval& a, const Interval& b) {
  return a.start < b.end && b.start < a.end;
}

bool contains(const Interval& a, const Interval& b) {
  return a.start <= b.start && b.end <= a.end;
}

// ---- Auditor ---------------------------------------------------------------

class Auditor {
public:
  Auditor(const uint8_t* data, std::size_t size, const Options& options)
      : data_(data), size_(size), options_(options) {}

  Report run() {
    parse_header();
    if (fatal_) {
      finalize();
      return report_;
    }
    walk_load_commands();
    cross_validate_segments();
    parse_linkedit_payloads();
    validate_main();
    if (options_.detect_hidden_gaps) {
      scan_hidden_gaps();
    }
    finalize();
    return report_;
  }

private:
  const uint8_t* data_;
  std::size_t size_;
  Options options_;
  Report report_;
  bool fatal_ = false;
  bool arm64_ = false;

  struct InternalSegment {
    SegmentInfo info;
    Interval file_range{};
    Interval vm_range{};
    bool is_text = false;
    bool is_linkedit = false;
  };
  struct InternalSection {
    SectionInfo info;
    Interval vm_range{};
    Interval file_range{};
  };
  struct LinkEditRange {
    Interval range{};
    std::string name;
  };

  std::vector<InternalSegment> segments_;
  std::vector<InternalSection> sections_;
  std::vector<LinkEditRange> linkedit_ranges_;

  const InternalSegment* text_segment_ = nullptr;
  const InternalSegment* linkedit_segment_ = nullptr;

  bool has_function_starts_ = false;
  Interval function_starts_range_{};
  bool has_dice_ = false;
  Interval dice_range_{};
  Interval crypt_range_{};

  void error(const std::string& code, const std::string& message,
             uint64_t location = 0) {
    report_.findings.push_back(
        Finding{Severity::Error, code, message, location});
  }

  void warn(const std::string& code, const std::string& message,
            uint64_t location = 0) {
    report_.findings.push_back(
        Finding{Severity::Warning, code, message, location});
  }

  void fatal(const std::string& code, const std::string& message,
             uint64_t location = 0) {
    error(code, message, location);
    fatal_ = true;
  }

  static bool is_zerofill_type(uint32_t flags) {
    const uint32_t type = flags & SECTION_TYPE;
    return type == S_ZEROFILL || type == S_GB_ZEROFILL ||
           type == S_THREAD_LOCAL_ZEROFILL;
  }

  void parse_header() {
    if (size_ < HEADER_SIZE_64) {
      fatal("MALFORMED_HEADER",
            "file is smaller than a mach_header_64 (32 bytes)");
      return;
    }
    const uint32_t magic = rd32(data_);
    if (magic == MH_CIGAM_64) {
      fatal("ENDIANNESS_UNSUPPORTED",
            "big-endian 64-bit Mach-O is not supported");
      return;
    }
    if (magic == FAT_MAGIC || magic == FAT_CIGAM) {
      fatal("FAT_BINARY_UNSUPPORTED",
            "universal/fat binaries are not supported; audit a thin slice");
      return;
    }
    if (magic != MH_MAGIC_64) {
      fatal("BAD_MAGIC",
            "not a little-endian 64-bit Mach-O (bad MH_MAGIC_64)", magic);
      return;
    }

    const uint32_t cpu_type = rd32(data_ + 4);
    const uint32_t file_type = rd32(data_ + 12);
    const uint32_t ncmds = rd32(data_ + 16);
    const uint32_t sizeofcmds = rd32(data_ + 20);

    if (cpu_type != CPU_TYPE_ARM64 && cpu_type != CPU_TYPE_X86_64) {
      fatal("UNSUPPORTED_CPU",
            "only CPU_TYPE_ARM64 and CPU_TYPE_X86_64 are supported",
            cpu_type);
      return;
    }
    arm64_ = (cpu_type == CPU_TYPE_ARM64);
    report_.cpu_type = cpu_type;
    report_.file_type = file_type;

    if (!in_range(size_, HEADER_SIZE_64,
                  static_cast<std::size_t>(sizeofcmds))) {
      fatal("LOAD_COMMANDS_OUT_OF_BOUNDS",
            "sizeofcmds extends past the end of the file", sizeofcmds);
      return;
    }
    if (ncmds == 0u) {
      fatal("NO_LOAD_COMMANDS", "image declares zero load commands");
    }
  }

  void walk_load_commands() {
    std::size_t off = HEADER_SIZE_64;
    const std::size_t cmds_end =
        HEADER_SIZE_64 + static_cast<std::size_t>(rd32(data_ + 20));
    const uint32_t ncmds = rd32(data_ + 16);

    for (uint32_t i = 0; i < ncmds; ++i) {
      if (off + 8u > cmds_end || off + 8u > size_) {
        fatal("LOAD_COMMAND_TRUNCATED",
              "load command table is truncated before all commands are read");
        return;
      }
      const uint32_t cmd = rd32(data_ + off);
      const uint32_t cmdsize = rd32(data_ + off + 4);
      if (cmdsize < 8u) {
        fatal("LOAD_COMMAND_BAD_SIZE",
              "load command cmdsize is smaller than 8 bytes", cmdsize);
        return;
      }
      if (!in_range(size_, off, static_cast<std::size_t>(cmdsize)) ||
          off + static_cast<std::size_t>(cmdsize) > cmds_end) {
        fatal("LOAD_COMMAND_OUT_OF_BOUNDS",
              "load command extends past the load command area");
        return;
      }

      switch (cmd) {
      case LC_SEGMENT_64:
        parse_segment(off, cmdsize);
        break;
      case LC_MAIN:
        parse_main(off, cmdsize);
        break;
      case LC_ENCRYPTION_INFO_64:
        parse_encryption(off, cmdsize);
        break;
      case LC_FUNCTION_STARTS:
        parse_linkedit_command(off, cmdsize, "LC_FUNCTION_STARTS",
                               &has_function_starts_, &function_starts_range_);
        break;
      case LC_DATA_IN_CODE:
        parse_linkedit_command(off, cmdsize, "LC_DATA_IN_CODE", &has_dice_,
                               &dice_range_);
        break;
      default:
        break;
      }
      off += static_cast<std::size_t>(cmdsize);
    }
  }

  void parse_segment(std::size_t off, uint32_t cmdsize) {
    if (cmdsize < SEGMENT_CMD_SIZE_64) {
      fatal("SEGMENT_BAD_SIZE",
            "LC_SEGMENT_64 cmdsize is smaller than 72 bytes", cmdsize);
      return;
    }
    InternalSegment seg;
    seg.info.name = read_name(data_ + off + 8, 16u);
    seg.info.vmaddr = rd64(data_ + off + 24);
    seg.info.vmsize = rd64(data_ + off + 32);
    seg.info.fileoff = rd64(data_ + off + 40);
    seg.info.filesize = rd64(data_ + off + 48);
    seg.info.maxprot = rd32(data_ + off + 56);
    seg.info.initprot = rd32(data_ + off + 60);
    const uint32_t nsects = rd32(data_ + off + 64);

    uint64_t vm_end = 0;
    uint64_t file_end = 0;
    if (!checked_add(seg.info.vmaddr, seg.info.vmsize, &vm_end) ||
        !checked_add(seg.info.fileoff, seg.info.filesize, &file_end)) {
      fatal("SEGMENT_RANGE_OVERFLOW",
            "segment address/offset arithmetic overflows 64 bits",
            seg.info.vmaddr);
      return;
    }
    seg.vm_range = Interval{seg.info.vmaddr, vm_end};
    seg.file_range = Interval{seg.info.fileoff, file_end};
    seg.is_text = (seg.info.name == "__TEXT");
    seg.is_linkedit = (seg.info.name == "__LINKEDIT");

    const std::size_t needed =
        SEGMENT_CMD_SIZE_64 +
        static_cast<std::size_t>(nsects) * SECTION_SIZE_64;
    if (cmdsize < needed) {
      fatal("SECTION_TABLE_OVERFLOW",
            "declared section count overflows the segment command", nsects);
      return;
    }

    for (uint32_t s = 0; s < nsects; ++s) {
      parse_section(off + SEGMENT_CMD_SIZE_64 +
                        static_cast<std::size_t>(s) * SECTION_SIZE_64,
                    seg);
    }

    segments_.push_back(std::move(seg));
    report_.segments.push_back(segments_.back().info);
  }

  void parse_section(std::size_t off, const InternalSegment& seg) {
    InternalSection sect;
    sect.info.segment_name = read_name(data_ + off, 16u);
    sect.info.name = read_name(data_ + off + 16, 16u);
    sect.info.addr = rd64(data_ + off + 32);
    sect.info.size = rd64(data_ + off + 40);
    sect.info.offset = rd32(data_ + off + 48);
    sect.info.flags = rd32(data_ + off + 64);

    uint64_t vm_end = 0;
    if (!checked_add(sect.info.addr, sect.info.size, &vm_end)) {
      fatal("SECTION_RANGE_OVERFLOW",
            "section virtual address arithmetic overflows 64 bits",
            sect.info.addr);
      return;
    }
    sect.vm_range = Interval{sect.info.addr, vm_end};

    const bool zerofill = is_zerofill_type(sect.info.flags);
    if (!zerofill) {
      uint64_t file_end = 0;
      if (!checked_add(static_cast<uint64_t>(sect.info.offset),
                       sect.info.size, &file_end)) {
        fatal("SECTION_RANGE_OVERFLOW",
              "section file offset arithmetic overflows 64 bits",
              sect.info.offset);
        return;
      }
      sect.file_range = Interval{sect.info.offset, file_end};
      if (sect.info.size != 0u) {
        if (!in_range(size_, sect.info.offset,
                      static_cast<std::size_t>(sect.info.size))) {
          fatal("SECTION_OUT_OF_BOUNDS",
                "section file range extends past the end of the image",
                sect.info.offset);
          return;
        }
        if (!contains(seg.file_range, sect.file_range)) {
          fatal("SECTION_OUTSIDE_SEGMENT",
                "section file range is not contained in its parent segment",
                sect.info.offset);
          return;
        }
      }
    }
    if (!contains(seg.vm_range, sect.vm_range) && sect.info.size != 0u) {
      fatal("SECTION_OUTSIDE_SEGMENT",
            "section virtual range is not contained in its parent segment",
            sect.info.addr);
      return;
    }

    const bool instruction_attr =
        (sect.info.flags &
         (S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS)) != 0u;
    const bool executable_segment =
        (seg.info.initprot & VM_PROT_EXECUTE) != 0u ||
        (seg.info.maxprot & VM_PROT_EXECUTE) != 0u;
    sect.info.executable =
        instruction_attr && executable_segment && seg.is_text;

    sections_.push_back(std::move(sect));
    report_.sections.push_back(sections_.back().info);
    if (sections_.back().info.executable) {
      report_.executable_sections.push_back(sections_.back().info);
    }
  }

  void parse_main(std::size_t off, uint32_t cmdsize) {
    if (cmdsize < MAIN_CMD_SIZE) {
      fatal("LC_MAIN_BAD_SIZE", "LC_MAIN cmdsize is smaller than 24 bytes",
            cmdsize);
      return;
    }
    if (report_.has_main) {
      error("DUPLICATE_LC_MAIN", "image contains more than one LC_MAIN");
    }
    report_.has_main = true;
    report_.entry_vmaddr = rd64(data_ + off + 8); // entryoff stored here
  }

  void parse_encryption(std::size_t off, uint32_t cmdsize) {
    if (cmdsize < ENCRYPTION_CMD_SIZE_64) {
      fatal("ENCRYPTION_BAD_SIZE",
            "LC_ENCRYPTION_INFO_64 cmdsize is smaller than 24 bytes",
            cmdsize);
      return;
    }
    if (report_.has_encryption) {
      error("DUPLICATE_ENCRYPTION_INFO",
            "image contains more than one LC_ENCRYPTION_INFO_64");
    }
    report_.has_encryption = true;
    const uint32_t cryptoff = rd32(data_ + off + 8);
    const uint32_t cryptsize = rd32(data_ + off + 12);
    report_.cryptid = rd32(data_ + off + 16);

    uint64_t crypt_end = 0;
    if (!checked_add(static_cast<uint64_t>(cryptoff),
                     static_cast<uint64_t>(cryptsize), &crypt_end)) {
      fatal("ENCRYPTION_RANGE_OVERFLOW",
            "cryptoff + cryptsize overflows 32/64 bits", cryptoff);
      return;
    }
    const Interval crypt_range{cryptoff, crypt_end};
    crypt_range_ = crypt_range;
    if (report_.cryptid != 0u) {
      warn("ENCRYPTED_NOT_DECRYPTED",
           "cryptid is non-zero: payload is FairPlay encrypted and cannot be "
           "scanned until decrypted",
           report_.cryptid);
    }
  }

  void parse_linkedit_command(std::size_t off, uint32_t cmdsize,
                              const char* name, bool* present,
                              Interval* range) {
    if (cmdsize < LINKEDIT_CMD_SIZE) {
      fatal("LINKEDIT_CMD_BAD_SIZE",
            std::string(name) + " cmdsize is smaller than 16 bytes", cmdsize);
      return;
    }
    if (*present) {
      error("DUPLICATE_LINKEDIT_COMMAND",
            std::string(name) + " appears more than once");
    }
    *present = true;
    const uint32_t dataoff = rd32(data_ + off + 8);
    const uint32_t datasize = rd32(data_ + off + 12);
    uint64_t end = 0;
    if (!checked_add(static_cast<uint64_t>(dataoff),
                     static_cast<uint64_t>(datasize), &end)) {
      fatal("LINKEDIT_RANGE_OVERFLOW",
            std::string(name) + " offset+size overflows", dataoff);
      return;
    }
    range->start = dataoff;
    range->end = end;
    if (datasize != 0u &&
        !in_range(size_, dataoff, static_cast<std::size_t>(datasize))) {
      fatal("LINKEDIT_OUT_OF_BOUNDS",
            std::string(name) + " payload extends past the end of the image",
            dataoff);
      return;
    }
    linkedit_ranges_.push_back(LinkEditRange{*range, name});
  }

  const InternalSection* find_executable_section(uint64_t vmaddr) const {
    for (const InternalSection& sect : sections_) {
      if (sect.info.executable &&
          vmaddr >= sect.vm_range.start && vmaddr < sect.vm_range.end) {
        return &sect;
      }
    }
    return nullptr;
  }

  void cross_validate_segments() {
    // All segments have been parsed; resolve stable pointers once.
    for (std::size_t i = 0; i < segments_.size(); ++i) {
      if (segments_[i].is_text) {
        text_segment_ = &segments_[i];
      }
      if (segments_[i].is_linkedit) {
        linkedit_segment_ = &segments_[i];
      }
    }

    if (report_.has_encryption) {
      if (text_segment_ == nullptr) {
        error("ENCRYPTION_WITHOUT_TEXT",
              "encryption info present but no __TEXT segment was found");
      } else if (!contains(text_segment_->file_range, crypt_range_)) {
        error("ENCRYPTION_OUTSIDE_TEXT",
              "[cryptoff, cryptoff+cryptsize) is not contained in __TEXT",
              crypt_range_.start);
      }
    }

    for (const InternalSegment& seg : segments_) {
      if (seg.info.filesize != 0u &&
          !in_range(size_,
                    static_cast<std::size_t>(seg.file_range.start),
                    static_cast<std::size_t>(seg.info.filesize))) {
        fatal("SEGMENT_OUT_OF_BOUNDS",
              "segment file range extends past the end of the image",
              seg.file_range.start);
        return;
      }
    }

    for (std::size_t i = 0; i < segments_.size(); ++i) {
      for (std::size_t j = i + 1; j < segments_.size(); ++j) {
        if (segments_[i].info.filesize != 0u &&
            segments_[j].info.filesize != 0u &&
            intervals_overlap(segments_[i].file_range,
                              segments_[j].file_range)) {
          error("SEGMENT_FILE_OVERLAP",
                "segments '" + segments_[i].info.name + "' and '" +
                    segments_[j].info.name + "' overlap in the file",
                segments_[j].file_range.start);
        }
        if (segments_[i].info.vmsize != 0u &&
            segments_[j].info.vmsize != 0u &&
            intervals_overlap(segments_[i].vm_range,
                              segments_[j].vm_range)) {
          error("SEGMENT_VM_OVERLAP",
                "segments '" + segments_[i].info.name + "' and '" +
                    segments_[j].info.name + "' overlap in virtual memory",
                segments_[j].vm_range.start);
        }
      }
    }

    if (text_segment_ == nullptr) {
      error("MISSING_TEXT_SEGMENT", "image has no __TEXT segment");
    }
    if (linkedit_segment_ == nullptr &&
        (has_function_starts_ || has_dice_)) {
      error("MISSING_LINKEDIT_SEGMENT",
            "function-starts/data-in-code present without __LINKEDIT");
    }
    if (linkedit_segment_ != nullptr) {
      for (const LinkEditRange& le : linkedit_ranges_) {
        if (le.range.end != le.range.start &&
            !contains(linkedit_segment_->file_range, le.range)) {
          error("LINKEDIT_OUTSIDE_SEGMENT",
                le.name + " payload is not contained in __LINKEDIT",
                le.range.start);
        }
      }
    }

  }

  // Strict ULEB128 decoder. Enforces the 10-byte hard limit, canonical
  // (minimal-length) encoding, 64-bit accumulation overflow and a normal
  // 0x00-terminated stream. Returns false and fills `error_code` on failure.
  static bool decode_uleb128(const uint8_t* p, std::size_t remaining,
                            uint64_t* value, std::size_t* consumed,
                            std::string* error_code) {
    uint64_t result = 0;
    std::size_t i = 0;
    while (i < remaining) {
      const uint8_t byte = p[i];
      const uint8_t payload = static_cast<uint8_t>(byte & 0x7fu);
      if (i == 9u) {
        if ((byte & 0x80u) != 0u) {
          *error_code = "ULEB128_TOO_LONG";
          return false;
        }
        if (payload > 0x0fu) {
          *error_code = "ULEB128_OVERFLOW";
          return false;
        }
      } else if (i >= 10u) {
        *error_code = "ULEB128_TOO_LONG";
        return false;
      }

      if (i > 0u && byte == 0x00u) {
        *error_code = "ULEB128_OVERLONG";
        return false;
      }

      const unsigned shift = static_cast<unsigned>(i) * 7u;
      if (i == 9u) {
        // The 10th byte contributes only bits 63.. ; a zero payload is a
        // legal (if rare) encoding whose value still fits in 64 bits.
        // Address-space wraparound is caught by the caller's addition.
      } else if (payload != 0u &&
                 (result &
                  (std::numeric_limits<uint64_t>::max() << shift)) != 0u) {
        *error_code = "ULEB128_OVERFLOW";
        return false;
      }
      result |= static_cast<uint64_t>(payload) << shift;
      ++i;

      if ((byte & 0x80u) == 0u) {
        *value = result;
        *consumed = i;
        return true;
      }
    }
    *error_code = "ULEB128_TRUNCATED";
    return false;
  }

  void parse_linkedit_payloads() {
    parse_function_starts();
    parse_data_in_code();
    validate_data_in_code();
  }

  void parse_function_starts() {
    if (!has_function_starts_ || text_segment_ == nullptr) {
      return;
    }
    const std::size_t start =
        static_cast<std::size_t>(function_starts_range_.start);
    const std::size_t length = static_cast<std::size_t>(
        function_starts_range_.end - function_starts_range_.start);

    if (length == 0u) {
      return; // Empty table is legal; no functions are declared.
    }
    if (!in_range(size_, start, length)) {
      error("FUNCTION_STARTS_OUT_OF_BOUNDS",
            "LC_FUNCTION_STARTS payload is outside the image",
            function_starts_range_.start);
      return;
    }

    const uint64_t base = text_segment_->info.vmaddr;
    uint64_t current = base;
    std::size_t cursor = start;
    const std::size_t end = start + length;
    bool terminated = false;

    while (cursor < end) {
      uint64_t delta = 0;
      std::size_t consumed = 0;
      std::string error_code;
      if (!decode_uleb128(data_ + cursor, end - cursor, &delta, &consumed,
                          &error_code)) {
        error(error_code,
              "malformed ULEB128 in LC_FUNCTION_STARTS: " + error_code,
              static_cast<uint64_t>(cursor));
        return;
      }
      cursor += consumed;
      if (delta == 0u) {
        terminated = true;
        break;
      }

      uint64_t next = 0;
      if (!checked_add(current, delta, &next)) {
        error("FUNCTION_STARTS_WRAPAROUND",
              "function start accumulation wraps the 64-bit address space",
              current);
        return;
      }
      if (next <= current) {
        error("FUNCTION_STARTS_NOT_INCREASING",
              "function start addresses must be strictly increasing", next);
        return;
      }

      if (arm64_ && (next & 0x3u) != 0u) {
        error("FUNCTION_START_MISALIGNED",
              "ARM64 function entry is not 4-byte aligned", next);
      }
      const InternalSection* sect = find_executable_section(next);
      if (sect == nullptr) {
        error("FUNCTION_START_NOT_EXECUTABLE",
              "function entry does not land in an executable __TEXT section",
              next);
      }
      current = next;
      report_.function_starts.push_back(current);
    }

    if (!terminated) {
      error("FUNCTION_STARTS_NOT_TERMINATED",
            "LC_FUNCTION_STARTS stream lacks a zero ULEB128 terminator",
            static_cast<uint64_t>(cursor));
    }
  }

  void parse_data_in_code() {
    if (!has_dice_) {
      return;
    }
    const std::size_t start = static_cast<std::size_t>(dice_range_.start);
    const std::size_t length =
        static_cast<std::size_t>(dice_range_.end - dice_range_.start);
    if (!in_range(size_, start, length)) {
      error("DATA_IN_CODE_OUT_OF_BOUNDS",
            "LC_DATA_IN_CODE payload is outside the image", dice_range_.start);
      return;
    }
    if ((length % DICE_ENTRY_SIZE) != 0u) {
      error("DATA_IN_CODE_BAD_SIZE",
            "LC_DATA_IN_CODE size is not a multiple of 8 bytes", length);
      return;
    }

    const std::size_t count = length / DICE_ENTRY_SIZE;
    report_.data_in_code.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
      const std::size_t p = start + i * DICE_ENTRY_SIZE;
      DataInCodeEntry entry;
      entry.offset = rd32(data_ + p);
      entry.length = rd16(data_ + p + 4);
      entry.kind = rd16(data_ + p + 6);
      report_.data_in_code.push_back(entry);
    }
  }

  bool vmaddr_in_executable_section(uint64_t vmaddr) const {
    return find_executable_section(vmaddr) != nullptr;
  }

  void validate_data_in_code() {
    if (!has_dice_ || text_segment_ == nullptr) {
      return;
    }
    const uint64_t text_base = text_segment_->info.vmaddr;
    uint32_t previous_offset = 0;
    for (std::size_t i = 0; i < report_.data_in_code.size(); ++i) {
      const DataInCodeEntry& entry = report_.data_in_code[i];
      if (entry.kind < 1u || entry.kind > 5u) {
        error("DATA_IN_CODE_BAD_KIND",
              "data_in_code_entry kind is outside the DICE_KIND range 1..5",
              entry.kind);
      }
      uint64_t end_off = 0;
      if (!checked_add(static_cast<uint64_t>(entry.offset),
                       static_cast<uint64_t>(entry.length), &end_off)) {
        error("DATA_IN_CODE_RANGE_OVERFLOW",
              "data_in_code_entry offset+length overflows", entry.offset);
        continue;
      }
      if (end_off > text_segment_->info.filesize) {
        error("DATA_IN_CODE_OUTSIDE_TEXT",
              "data island is not contained in __TEXT", entry.offset);
      }
      const uint64_t vm_start = text_base + entry.offset;
      if (!vmaddr_in_executable_section(vm_start)) {
        error("DATA_IN_CODE_NOT_EXECUTABLE",
              "data island does not start inside an executable section",
              vm_start);
      }

      if (i > 0u) {
        if (entry.offset < previous_offset) {
          error("DATA_IN_CODE_UNORDERED",
                "data_in_code entries are not sorted by offset", entry.offset);
        } else if (static_cast<uint64_t>(entry.offset) <
                   static_cast<uint64_t>(previous_offset) +
                       report_.data_in_code[i - 1].length) {
          error("DATA_IN_CODE_OVERLAP",
                "overlapping data_in_code_entry intervals", entry.offset);
        }
      }
      previous_offset = entry.offset;

      const Interval island{vm_start, text_base + end_off};
      for (uint64_t fn : report_.function_starts) {
        if (fn >= island.start && fn < island.end) {
          error("DATA_IN_CODE_COVERS_FUNCTION",
                "data island masks a declared function entry (shadow function "
                "obfuscation)",
                fn);
        }
      }
    }
  }

  void validate_main() {
    if (!report_.has_main) {
      error("MISSING_LC_MAIN", "image has no LC_MAIN load command");
      return;
    }
    if (text_segment_ == nullptr) {
      return;
    }
    const uint64_t entryoff = report_.entry_vmaddr;
    if (entryoff >= text_segment_->info.filesize) {
      error("ENTRY_OUTSIDE_TEXT",
            "LC_MAIN entryoff is outside the __TEXT file range", entryoff);
      return;
    }
    const uint64_t entry_vm = text_segment_->info.vmaddr + entryoff;
    report_.entry_vmaddr = entry_vm;

    if (arm64_ && (entryoff & 0x3u) != 0u) {
      error("ENTRY_MISALIGNED",
            "ARM64 LC_MAIN entryoff is not 4-byte aligned", entryoff);
    }
    if (find_executable_section(entry_vm) == nullptr) {
      error("ENTRY_NOT_EXECUTABLE",
            "LC_MAIN entry does not land in an executable __TEXT section",
            entry_vm);
      return;
    }
    if (options_.entry_must_be_function_start) {
      const bool hit =
          std::find(report_.function_starts.begin(),
                    report_.function_starts.end(), entry_vm) !=
          report_.function_starts.end();
      if (!hit) {
        error("ENTRY_NOT_FUNCTION_START",
              "LC_MAIN entry does not match any LC_FUNCTION_STARTS boundary",
              entry_vm);
      }
    }
  }

  bool looks_like_padding(std::size_t file_start, std::size_t len) const {
    const uint8_t* p = data_ + file_start;
    bool all_zero = true;
    for (std::size_t i = 0; i < len; ++i) {
      if (p[i] != 0u) {
        all_zero = false;
        break;
      }
    }
    if (all_zero) {
      return true;
    }
    if (arm64_) {
      if ((len % 4u) != 0u) {
        return false;
      }
      for (std::size_t i = 0; i < len; i += 4u) {
        if (p[i] != ARM64_NOP || p[i + 1] != 0x20u || p[i + 2] != 0x03u ||
            p[i + 3] != 0xd5u) {
          return false;
        }
      }
      return true;
    }
    for (std::size_t i = 0; i < len; ++i) {
      if (p[i] != 0x90u) { // x86_64 NOP
        return false;
      }
    }
    return true;
  }

  // Split an uncovered run into maximal non-padding slices. Padding islands
  // (zero runs or architecture NOP sleds) are legitimate and skipped; only
  // non-padding slices at or beyond the threshold are reported as caves.
  void evaluate_gap_run(std::size_t section_file_off, std::size_t run_start,
                        std::size_t run_len, uint32_t threshold) {
    std::vector<uint8_t> is_padding(run_len, 0u);
    for (std::size_t i = 0; i < run_len; ++i) {
      is_padding[i] =
          looks_like_padding(section_file_off + run_start + i, 1u) ? 1u : 0u;
    }
    if (arm64_) {
      const std::size_t abs_start = section_file_off + run_start;
      for (std::size_t off = abs_start; off + 4u <= abs_start + run_len;) {
        if (looks_like_padding(off, 4u)) {
          const std::size_t rel = off - abs_start;
          for (std::size_t k = 0; k < 4u; ++k) {
            is_padding[rel + k] = 1u;
          }
          off += 4u;
        } else {
          off += 1u;
        }
      }
    }
    std::size_t i = 0;
    while (i < run_len) {
      if (is_padding[i] != 0u) {
        ++i;
        continue;
      }
      std::size_t j = i + 1u;
      while (j < run_len && is_padding[j] == 0u) {
        ++j;
      }
      if (j - i >= threshold) {
        warn("HIDDEN_CODE_GAP",
             "uncovered non-padding byte run in executable section may hide "
             "a code cave / shadow function",
             static_cast<uint64_t>(section_file_off + run_start + i));
      }
      i = j;
    }
  }

  void scan_hidden_gaps() {
    if (text_segment_ == nullptr) {
      return;
    }
    const uint64_t text_base = text_segment_->info.vmaddr;

    for (const InternalSection& sect : sections_) {
      if (!sect.info.executable || sect.info.size == 0u) {
        continue;
      }
      const std::size_t base_off = sect.info.offset;
      const std::size_t sect_len = static_cast<std::size_t>(sect.info.size);
      std::vector<uint8_t> covered(sect_len, 0u);

      const auto mark_vm = [&](uint64_t vm_start, uint64_t vm_end) {
        if (vm_end <= sect.vm_range.start || vm_start >= sect.vm_range.end) {
          return;
        }
        const uint64_t lo = std::max(vm_start, sect.vm_range.start);
        const uint64_t hi = std::min(vm_end, sect.vm_range.end);
        const std::size_t s =
            static_cast<std::size_t>(lo - sect.vm_range.start);
        const std::size_t e =
            static_cast<std::size_t>(hi - sect.vm_range.start);
        for (std::size_t k = s; k < e; ++k) {
          covered[k] = 1u;
        }
      };

      // Cover declared function bodies only: from each boundary up to the
      // next boundary. Bytes after the final function stay uncovered so that
      // an appended code cave / shadow function can be detected.
      std::vector<uint64_t> bounds;
      for (uint64_t fn : report_.function_starts) {
        if (fn >= sect.vm_range.start && fn < sect.vm_range.end) {
          bounds.push_back(fn);
        }
      }
      std::sort(bounds.begin(), bounds.end());
      for (std::size_t i = 0; i < bounds.size(); ++i) {
        const uint64_t start_vm = bounds[i];
        if (i + 1u < bounds.size()) {
          mark_vm(start_vm, bounds[i + 1u]);
        } else {
          mark_vm(start_vm, start_vm + 1u); // the boundary byte itself
        }
      }

      // Cover legitimate data islands.
      for (const DataInCodeEntry& entry : report_.data_in_code) {
        const uint64_t vm_start = text_base + entry.offset;
        const uint64_t vm_end =
            vm_start + static_cast<uint64_t>(entry.length);
        mark_vm(vm_start, vm_end);
      }

      const uint32_t threshold = options_.hidden_gap_threshold;
      std::size_t run = 0;
      std::size_t run_start = 0;
      for (std::size_t i = 0; i <= sect_len; ++i) {
        if (i < sect_len && covered[i] == 0u) {
          if (run == 0u) {
            run_start = i;
          }
          ++run;
        } else if (run != 0u) {
          evaluate_gap_run(base_off, run_start, run, threshold);
          run = 0;
        }
      }
    }
  }

  void finalize() {
    std::stable_sort(report_.findings.begin(), report_.findings.end(),
                     [](const Finding& a, const Finding& b) {
                       if (a.severity != b.severity) {
                         return a.severity == Severity::Error;
                       }
                       return a.code < b.code;
                     });
  }

}; // class Auditor

} // namespace

// ---- Report member functions -----------------------------------------------

bool Report::ok() const {
  return !has_error();
}

bool Report::has_error() const {
  for (const Finding& finding : findings) {
    if (finding.severity == Severity::Error) {
      return true;
    }
  }
  return false;
}

bool Report::has_code(std::string_view code) const {
  return find(code) != nullptr;
}

const Finding* Report::find(std::string_view code) const {
  for (const Finding& finding : findings) {
    if (finding.code == code) {
      return &finding;
    }
  }
  return nullptr;
}

std::vector<const Finding*> Report::findings_with_code(
    std::string_view code) const {
  std::vector<const Finding*> result;
  for (const Finding& finding : findings) {
    if (finding.code == code) {
      result.push_back(&finding);
    }
  }
  return result;
}

// ---- Public entry points ---------------------------------------------------

Report audit(const uint8_t* data, std::size_t size, const Options& options) {
  if (data == nullptr && size != 0u) {
    Report report;
    report.findings.push_back(
        Finding{Severity::Error, "NULL_INPUT", "null input buffer"});
    return report;
  }
  Auditor auditor(data, size, options);
  return auditor.run();
}

Report audit(const std::vector<uint8_t>& data, const Options& options) {
  return audit(data.data(), data.size(), options);
}

Report audit_file(const std::string& path, const Options& options) {
  std::ifstream stream(path, std::ios::binary);
  if (!stream) {
    Report report;
    report.findings.push_back(Finding{
        Severity::Error, "IO_ERROR", "cannot open file: " + path});
    return report;
  }
  std::vector<uint8_t> buffer((std::istreambuf_iterator<char>(stream)),
                              std::istreambuf_iterator<char>());
  return audit(buffer, options);
}

} // namespace macho_audit
