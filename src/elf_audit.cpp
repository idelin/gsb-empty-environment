#include "elfsec/elf_audit.h"

#include <cstring>
#include <fstream>
#include <limits>
#include <set>
#include <string>
#include <string_view>

namespace elfsec {

namespace {

// ---------------------------------------------------------------------------
// ELF64 / little-endian constants.
// ---------------------------------------------------------------------------

constexpr std::size_t kEiNident = 16;
constexpr unsigned char kElfMagic[4] = {0x7f, 'E', 'L', 'F'};
constexpr uint8_t kElfclass64 = 2;
constexpr uint8_t kElfdata2lsb = 1;
constexpr uint8_t kEvCurrent = 1;

constexpr uint16_t kEhdrSize64 = 64;
constexpr uint16_t kPhdrSize64 = 56;
constexpr uint16_t kShdrSize64 = 64;
constexpr uint16_t kDynSize64 = 16;

constexpr uint32_t kPtLoad = 1;
constexpr uint32_t kPtDynamic = 2;
constexpr uint32_t kPtGnuRelro = 0x6474e552;

constexpr uint32_t kPfX = 1;
constexpr uint32_t kPfW = 2;
constexpr uint32_t kPfR = 4;

constexpr int64_t kDtNull = 0;
constexpr int64_t kDtPltgot = 3;
constexpr int64_t kDtStrtab = 5;
constexpr int64_t kDtStrsz = 10;
constexpr int64_t kDtRpath = 15;
constexpr int64_t kDtInitArray = 25;
constexpr int64_t kDtFiniArray = 26;
constexpr int64_t kDtInitArraysz = 27;
constexpr int64_t kDtFiniArraysz = 28;
constexpr int64_t kDtFlags = 30;
constexpr int64_t kDtRunpath = 29;
constexpr int64_t kDtRelrsz = 35;
constexpr int64_t kDtRelr = 36;
constexpr int64_t kDtRelrent = 37;
constexpr int64_t kDtFlags1 = 0x6ffffefb;

constexpr uint32_t kShtProgbits = 1;

constexpr uint32_t kDfBindNow = 0x8;
constexpr uint32_t kDf1Now = 0x1;

// ---------------------------------------------------------------------------
// Little-endian decoding. All multi-byte ELF fields are little endian.
// ---------------------------------------------------------------------------

inline uint16_t bswap16(uint16_t v) {
#if defined(__GNUC__) || defined(__clang__)
  return static_cast<uint16_t>(__builtin_bswap16(v));
#else
  return static_cast<uint16_t>((static_cast<uint32_t>(v) << 8) |
                               (static_cast<uint32_t>(v) >> 8));
#endif
}

inline uint32_t bswap32(uint32_t v) {
#if defined(__GNUC__) || defined(__clang__)
  return __builtin_bswap32(v);
#else
  return ((v & 0x000000ffu) << 24) | ((v & 0x0000ff00u) << 8) |
         ((v & 0x00ff0000u) >> 8) | ((v & 0xff000000u) >> 24);
#endif
}

inline uint64_t bswap64(uint64_t v) {
#if defined(__GNUC__) || defined(__clang__)
  return __builtin_bswap64(v);
#else
  return (static_cast<uint64_t>(bswap32(static_cast<uint32_t>(v))) << 32) |
         static_cast<uint64_t>(bswap32(static_cast<uint32_t>(v >> 32)));
#endif
}

#if defined(__BYTE_ORDER__) && defined(__ORDER_LITTLE_ENDIAN__)
constexpr bool kHostLittleEndian =
    (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__);
#else
inline bool host_little_endian() {
  const uint16_t probe = 1;
  uint8_t byte = 0;
  std::memcpy(&byte, &probe, 1);
  return byte == 1;
}
const bool kHostLittleEndian = host_little_endian();
#endif

inline uint16_t load_le16(const uint8_t* p) {
  uint16_t raw;
  std::memcpy(&raw, p, sizeof(raw));
  return kHostLittleEndian ? raw : bswap16(raw);
}

inline uint32_t load_le32(const uint8_t* p) {
  uint32_t raw;
  std::memcpy(&raw, p, sizeof(raw));
  return kHostLittleEndian ? raw : bswap32(raw);
}

inline uint64_t load_le64(const uint8_t* p) {
  uint64_t raw;
  std::memcpy(&raw, p, sizeof(raw));
  return kHostLittleEndian ? raw : bswap64(raw);
}

// Computes base + add; returns false on 64-bit wraparound.
inline bool checked_add_u64(uint64_t base, uint64_t add, uint64_t* out) {
  if (add > std::numeric_limits<uint64_t>::max() - base) {
    return false;
  }
  *out = base + add;
  return true;
}

// ---------------------------------------------------------------------------
// Bounds-checked view over the raw image.
// ---------------------------------------------------------------------------

class Image {
 public:
  Image(const uint8_t* data, std::size_t size) : data_(data), size_(size) {}

  bool in_range(std::size_t offset, std::size_t len) const {
    return len <= size_ && offset <= size_ - len;
  }

  const uint8_t* ptr(std::size_t offset) const { return data_ + offset; }

  std::optional<uint8_t> u8(std::size_t off) const {
    if (!in_range(off, 1)) return std::nullopt;
    return data_[off];
  }
  std::optional<uint16_t> u16(std::size_t off) const {
    if (!in_range(off, 2)) return std::nullopt;
    return load_le16(data_ + off);
  }
  std::optional<uint32_t> u32(std::size_t off) const {
    if (!in_range(off, 4)) return std::nullopt;
    return load_le32(data_ + off);
  }
  std::optional<uint64_t> u64(std::size_t off) const {
    if (!in_range(off, 8)) return std::nullopt;
    return load_le64(data_ + off);
  }

  std::size_t size() const { return size_; }

 private:
  const uint8_t* data_;
  std::size_t size_;
};

struct ProgramHeader {
  uint32_t type = 0;
  uint32_t flags = 0;
  uint64_t offset = 0;
  uint64_t vaddr = 0;
  uint64_t paddr = 0;
  uint64_t filesz = 0;
  uint64_t memsz = 0;
  uint64_t align = 0;
};

struct SectionHeader {
  uint32_t name_off = 0;
  uint32_t type = 0;
  uint64_t flags = 0;
  uint64_t addr = 0;
  uint64_t offset = 0;
  uint64_t size = 0;
  uint32_t link = 0;
  uint32_t info = 0;
  uint64_t addralign = 0;
  uint64_t entsize = 0;
};

struct DynamicValue {
  bool present = false;
  uint64_t value = 0;
};

struct DynamicTags {
  DynamicValue relr;
  DynamicValue relrsz;
  DynamicValue relrent;
  DynamicValue rpath;
  DynamicValue runpath;
  DynamicValue strtab;
  DynamicValue strsz;
  DynamicValue pltgot;
  DynamicValue init_array;
  DynamicValue init_arraysz;
  DynamicValue fini_array;
  DynamicValue fini_arraysz;
  DynamicValue flags;
  DynamicValue flags1;
};

struct RelroRegion {
  const char* name;
  FindingCode gap_code;
  uint64_t va;
  uint64_t size;
};

// ---------------------------------------------------------------------------
// Auditor: holds all per-image state.
// ---------------------------------------------------------------------------

class Auditor {
 public:
  Auditor(const uint8_t* data, std::size_t size, AuditOptions options)
      : image_(data, size), options_(options) {}

  AuditReport run() {
    AuditReport report;
    if (!parse_ehdr_and_phdrs(report)) {
      finalize(report);
      return report;
    }
    parse_dynamic(report);
    parse_sections(report);
    setup_strtab(report);
    audit_paths(report);
    audit_relr(report);
    audit_relro(report);
    report.full_relro = full_relro_;
    finalize(report);
    return report;
  }

 private:
  Image image_;
  AuditOptions options_;
  std::vector<ProgramHeader> phdrs_;
  std::vector<SectionHeader> shdrs_;
  DynamicTags dyn_{};
  const ProgramHeader* dynamic_phdr_ = nullptr;
  bool full_relro_ = false;
  bool strtab_ok_ = false;
  uint64_t strtab_va_ = 0;
  uint64_t strtab_size_ = 0;
  std::string shstrtab_storage_;
  const char* shstrtab_ = nullptr;
  std::size_t shstrtab_size_ = 0;

  static void push(AuditReport* r, FindingCode code, Severity sev,
                   std::string msg, uint64_t va = 0, uint64_t off = 0,
                   uint64_t size = 0) {
    Finding f;
    f.code = code;
    f.severity = sev;
    f.message = std::move(msg);
    f.va = va;
    f.file_offset = off;
    f.size = size;
    r->findings.push_back(std::move(f));
  }

  static void err(AuditReport* r, FindingCode code, std::string msg,
                  uint64_t va = 0, uint64_t off = 0, uint64_t size = 0) {
    push(r, code, Severity::kError, std::move(msg), va, off, size);
  }

  void warn(AuditReport* r, FindingCode code, std::string msg,
            uint64_t va = 0, uint64_t off = 0, uint64_t size = 0) {
    push(r, code, Severity::kWarning, std::move(msg), va, off, size);
  }

  // First PT_LOAD whose [vaddr, vaddr+memsz) contains va.
  const ProgramHeader* load_for_va(uint64_t va) const {
    for (const auto& ph : phdrs_) {
      if (ph.type != kPtLoad) continue;
      uint64_t end;
      if (!checked_add_u64(ph.vaddr, ph.memsz, &end)) continue;
      if (va >= ph.vaddr && va < end) return &ph;
    }
    return nullptr;
  }

  // Exact VA -> file offset translation through a PT_LOAD. The translated
  // range must be backed by the file (filesz) and fit in the image.
  bool va_to_file(uint64_t va, uint64_t size, uint64_t* file_off) const {
    const ProgramHeader* ph = load_for_va(va);
    if (ph == nullptr) return false;
    if (va < ph->vaddr) return false;
    uint64_t delta = va - ph->vaddr;
    if (delta > ph->filesz || size > ph->filesz - delta) return false;
    uint64_t off;
    if (!checked_add_u64(ph->offset, delta, &off)) return false;
    std::size_t off_sz = static_cast<std::size_t>(off);
    std::size_t size_sz = static_cast<std::size_t>(size);
    if (!image_.in_range(off_sz, size_sz)) {
      return false;
    }
    *file_off = off;
    return true;
  }

  bool parse_ehdr_and_phdrs(AuditReport& report) {
    if (image_.size() < kEiNident) {
      err(&report, FindingCode::kElfTruncated,
          "image smaller than ELF e_ident (16 bytes)");
      return false;
    }
    const uint8_t* ident = image_.ptr(0);
    if (std::memcmp(ident, kElfMagic, sizeof(kElfMagic)) != 0) {
      err(&report, FindingCode::kElfBadMagic, "bad ELF magic");
      return false;
    }
    if (ident[4] != kElfclass64) {
      err(&report, FindingCode::kElfBadClass,
          "not an ELF64 object (EI_CLASS != 2)");
      return false;
    }
    if (ident[5] != kElfdata2lsb) {
      err(&report, FindingCode::kElfBadData,
          "not little-endian (EI_DATA != 1)");
      return false;
    }
    if (ident[6] != kEvCurrent) {
      err(&report, FindingCode::kElfBadVersion, "bad EI_VERSION");
      return false;
    }
    if (image_.size() < kEhdrSize64) {
      err(&report, FindingCode::kElfTruncated, "truncated ELF64 header");
      return false;
    }
    auto ehsize = image_.u16(52);
    auto phentsize = image_.u16(54);
    if (!ehsize || *ehsize != kEhdrSize64) {
      err(&report, FindingCode::kElfBadHeader, "unexpected e_ehsize");
      return false;
    }
    if (!phentsize || *phentsize != kPhdrSize64) {
      err(&report, FindingCode::kElfBadHeader, "unexpected e_phentsize");
      return false;
    }
    auto e_version = image_.u32(20);
    if (!e_version || *e_version != kEvCurrent) {
      err(&report, FindingCode::kElfBadVersion, "bad e_version");
      return false;
    }

    auto phoff = image_.u64(32);
    auto phnum16 = image_.u16(56);
    if (!phoff || !phnum16) {
      err(&report, FindingCode::kElfBadHeader,
          "missing program header table");
      return false;
    }
    uint64_t phnum = *phnum16;
    uint64_t table_bytes;
    if (!checked_add_u64(*phoff, phnum * kPhdrSize64, &table_bytes) ||
        table_bytes > image_.size()) {
      err(&report, FindingCode::kElfProgramHeadersOutOfRange,
          "program header table wraps or exceeds file length");
      return false;
    }

    phdrs_.reserve(static_cast<std::size_t>(phnum));
    for (uint64_t i = 0; i < phnum; ++i) {
      std::size_t base =
          static_cast<std::size_t>(*phoff + i * kPhdrSize64);
      ProgramHeader ph;
      ph.type = load_le32(image_.ptr(base + 0));
      ph.flags = load_le32(image_.ptr(base + 4));
      ph.offset = load_le64(image_.ptr(base + 8));
      ph.vaddr = load_le64(image_.ptr(base + 16));
      ph.paddr = load_le64(image_.ptr(base + 24));
      ph.filesz = load_le64(image_.ptr(base + 32));
      ph.memsz = load_le64(image_.ptr(base + 40));
      ph.align = load_le64(image_.ptr(base + 48));

      uint64_t file_end;
      uint64_t va_end;
      if (!checked_add_u64(ph.offset, ph.filesz, &file_end) ||
          !checked_add_u64(ph.vaddr, ph.memsz, &va_end)) {
        err(&report, FindingCode::kElfSegmentOverflow,
            "program header range 64-bit wraparound", ph.vaddr, ph.offset);
        return false;
      }
      if (file_end > image_.size()) {
        err(&report, FindingCode::kElfSegmentOutOfRange,
            "program header file range exceeds file length", ph.vaddr,
            ph.offset, ph.filesz);
        return false;
      }
      phdrs_.push_back(ph);
    }
    return true;
  }

  static void set_tag(DynamicValue* slot, uint64_t value) {
    if (!slot->present) {
      slot->present = true;
      slot->value = value;
    }
  }

  void parse_dynamic(AuditReport& report) {
    for (const auto& ph : phdrs_) {
      if (ph.type == kPtDynamic) {
        dynamic_phdr_ = &ph;
        break;
      }
    }
    if (dynamic_phdr_ == nullptr) {
      err(&report, FindingCode::kElfDynamicMissing,
          "object has no PT_DYNAMIC segment");
      return;
    }
    const ProgramHeader& dph = *dynamic_phdr_;
    if (dph.filesz < kDynSize64) {
      err(&report, FindingCode::kElfDynamicTruncated,
          "PT_DYNAMIC smaller than one Elf64_Dyn", dph.vaddr, dph.offset,
          dph.filesz);
      return;
    }
    if (dph.filesz % kDynSize64 != 0) {
      err(&report, FindingCode::kElfDynamicOverflow,
          "PT_DYNAMIC size is not a multiple of Elf64_Dyn", dph.vaddr,
          dph.offset, dph.filesz);
      return;
    }
    uint64_t count = dph.filesz / kDynSize64;
    bool saw_null = false;
    for (uint64_t i = 0; i < count; ++i) {
      std::size_t off =
          static_cast<std::size_t>(dph.offset + i * kDynSize64);
      int64_t tag = static_cast<int64_t>(load_le64(image_.ptr(off)));
      uint64_t val = load_le64(image_.ptr(off + 8));
      if (tag == kDtNull) {
        saw_null = true;
        break;
      }
      switch (tag) {
        case kDtRelr:
          set_tag(&dyn_.relr, val);
          break;
        case kDtRelrsz:
          set_tag(&dyn_.relrsz, val);
          break;
        case kDtRelrent:
          set_tag(&dyn_.relrent, val);
          break;
        case kDtRpath:
          set_tag(&dyn_.rpath, val);
          break;
        case kDtRunpath:
          set_tag(&dyn_.runpath, val);
          break;
        case kDtStrtab:
          set_tag(&dyn_.strtab, val);
          break;
        case kDtStrsz:
          set_tag(&dyn_.strsz, val);
          break;
        case kDtPltgot:
          set_tag(&dyn_.pltgot, val);
          break;
        case kDtInitArray:
          set_tag(&dyn_.init_array, val);
          break;
        case kDtInitArraysz:
          set_tag(&dyn_.init_arraysz, val);
          break;
        case kDtFiniArray:
          set_tag(&dyn_.fini_array, val);
          break;
        case kDtFiniArraysz:
          set_tag(&dyn_.fini_arraysz, val);
          break;
        case kDtFlags:
          set_tag(&dyn_.flags, val);
          break;
        case kDtFlags1:
          set_tag(&dyn_.flags1, val);
          break;
        default:
          break;
      }
    }
    if (!saw_null) {
      err(&report, FindingCode::kElfDynamicTruncated,
          "PT_DYNAMIC has no terminating DT_NULL", dph.vaddr, dph.offset,
          dph.filesz);
    }
    bool bind_now =
        (dyn_.flags.present &&
         (dyn_.flags.value & kDfBindNow) != 0) ||
        (dyn_.flags1.present && (dyn_.flags1.value & kDf1Now) != 0);
    full_relro_ = bind_now;
  }

  // Best-effort section header parse; used only to locate .got / .got.plt and
  // to name sections. All accesses are bounds checked and failures are
  // non-fatal (the gate keeps working from program-header data).
  void parse_sections(AuditReport& /*report*/) {
    auto shoff = image_.u64(40);
    auto shentsize = image_.u16(58);
    auto shnum16 = image_.u16(60);
    auto shstrndx16 = image_.u16(62);
    if (!shoff || !shentsize || !shnum16 || *shoff == 0 ||
        *shentsize != kShdrSize64) {
      return;
    }
    uint64_t shnum = *shnum16;
    uint64_t table_end;
    if (!checked_add_u64(*shoff, shnum * kShdrSize64, &table_end) ||
        table_end > image_.size()) {
      return;
    }
    shdrs_.reserve(static_cast<std::size_t>(shnum));
    for (uint64_t i = 0; i < shnum; ++i) {
      std::size_t base =
          static_cast<std::size_t>(*shoff + i * kShdrSize64);
      SectionHeader sh;
      sh.name_off = load_le32(image_.ptr(base + 0));
      sh.type = load_le32(image_.ptr(base + 4));
      sh.flags = load_le64(image_.ptr(base + 8));
      sh.addr = load_le64(image_.ptr(base + 16));
      sh.offset = load_le64(image_.ptr(base + 24));
      sh.size = load_le64(image_.ptr(base + 32));
      sh.link = load_le32(image_.ptr(base + 40));
      sh.info = load_le32(image_.ptr(base + 44));
      sh.addralign = load_le64(image_.ptr(base + 48));
      sh.entsize = load_le64(image_.ptr(base + 56));
      shdrs_.push_back(sh);
    }
    if (!shstrndx16 || *shstrndx16 >= shnum) return;
    const SectionHeader& str = shdrs_[*shstrndx16];
    uint64_t str_end;
    if (!checked_add_u64(str.offset, str.size, &str_end) ||
        str_end > image_.size() || str.size == 0) {
      return;
    }
    shstrtab_storage_.assign(
        reinterpret_cast<const char*>(image_.ptr(
            static_cast<std::size_t>(str.offset))),
        static_cast<std::size_t>(str.size));
    shstrtab_ = shstrtab_storage_.data();
    shstrtab_size_ = shstrtab_storage_.size();
  }

  const char* section_name(const SectionHeader& sh) const {
    if (shstrtab_ == nullptr || sh.name_off >= shstrtab_size_) {
      return "";
    }
    return shstrtab_ + sh.name_off;
  }

  void setup_strtab(AuditReport& report) {
    if (!dyn_.strtab.present) {
      err(&report, FindingCode::kElfStrtabMissing,
          "PT_DYNAMIC lacks DT_STRTAB");
      return;
    }
    strtab_va_ = dyn_.strtab.value;
    strtab_size_ = dyn_.strsz.present ? dyn_.strsz.value : 0;
    if (strtab_size_ == 0) {
      err(&report, FindingCode::kElfStrtabMissing,
          "DT_STRSZ missing or zero");
      return;
    }
    uint64_t str_end;
    if (!checked_add_u64(strtab_va_, strtab_size_, &str_end)) {
      err(&report, FindingCode::kElfStrtabOverflow,
          "string table VA range wraps", strtab_va_, 0, strtab_size_);
      return;
    }
    uint64_t file_off;
    if (!va_to_file(strtab_va_, strtab_size_, &file_off)) {
      err(&report, FindingCode::kElfStrtabUnmapped,
          "string table not fully backed by a PT_LOAD", strtab_va_, 0,
          strtab_size_);
      return;
    }
    strtab_ok_ = true;
  }

  // Returns a NUL-terminated view into the image for the dynamic string at
  // strtab index.
  std::optional<std::string_view> dyn_string(uint64_t index,
                                             AuditReport& report,
                                             FindingCode bad_code) {
    if (!strtab_ok_ || index >= strtab_size_) {
      err(&report, bad_code, "dynamic string index out of string table",
          index);
      return std::nullopt;
    }
    uint64_t file_off;
    uint64_t string_va;
    if (!checked_add_u64(strtab_va_, index, &string_va) ||
        !va_to_file(string_va, strtab_size_ - index, &file_off)) {
      err(&report, bad_code, "dynamic string not backed by file", index);
      return std::nullopt;
    }
    const char* begin = reinterpret_cast<const char*>(
        image_.ptr(static_cast<std::size_t>(file_off)));
    std::size_t max_len =
        static_cast<std::size_t>(strtab_size_ - index);
    std::size_t len = 0;
    while (len < max_len && begin[len] != '\0') ++len;
    if (len == max_len) {
      err(&report, FindingCode::kElfStringUnterminated,
          "dynamic string is not NUL terminated", index);
      return std::nullopt;
    }
    return std::string_view(begin, len);
  }

  static bool starts_with(std::string_view s, std::string_view prefix) {
    return s.size() >= prefix.size() &&
           s.compare(0, prefix.size(), prefix) == 0;
  }

  static bool is_temp_dir(std::string_view path) {
    static constexpr std::string_view kTempDirs[] = {
        "/tmp", "/var/tmp", "/dev/shm"};
    for (std::string_view dir : kTempDirs) {
      if (path == dir || starts_with(path, std::string(dir) + "/")) {
        return true;
      }
    }
    return false;
  }

  // Audits one ':'-separated search path list.
  void audit_path_list(std::string_view list, bool is_rpath,
                       AuditReport& report) {
    std::size_t start = 0;
    while (true) {
      std::size_t colon = list.find(':', start);
      std::string_view token =
          colon == std::string_view::npos
              ? list.substr(start)
              : list.substr(start, colon - start);

      if (token.empty()) {
        err(&report, FindingCode::kPathEmpty,
            std::string(is_rpath ? "DT_RPATH" : "DT_RUNPATH") +
                " contains an empty path entry (current directory)");
      } else {
        bool absolute = token.front() == '/';
        bool origin = starts_with(token, "$ORIGIN/") ||
                      starts_with(token, "${ORIGIN}/") ||
                      token == "$ORIGIN" || token == "${ORIGIN}";
        if (!absolute && !origin) {
          err(&report, FindingCode::kPathRelative,
              std::string("relative search path '") +
                  std::string(token) + "' enables library hijacking");
        }
        // Reject any ".." path component (e.g. /a/../b or ../x).
        for (std::size_t i = 0; i + 1 < token.size(); ++i) {
          if (token[i] == '.' && token[i + 1] == '.') {
            bool left = (i == 0) || (token[i - 1] == '/');
            std::size_t after = i + 2;
            bool right =
                (after == token.size()) || (token[after] == '/');
            if (left && right) {
              err(&report, FindingCode::kPathParentTraversal,
                  std::string("search path '") + std::string(token) +
                      "' contains a '..' traversal component");
              break;
            }
          }
        }
        if (is_temp_dir(token)) {
          err(&report, FindingCode::kPathTempDirectory,
              std::string("search path '") + std::string(token) +
                  "' points at a world-writable temporary directory");
        }
      }

      if (colon == std::string_view::npos) break;
      start = colon + 1;
    }
  }

  void audit_paths(AuditReport& report) {
    if (dyn_.rpath.present) {
      Severity sev = options_.disallow_rpath ? Severity::kError
                                             : Severity::kWarning;
      push(&report, FindingCode::kRpathPresent, sev,
           "DT_RPATH is deprecated and unsafe; use DT_RUNPATH");
      auto path =
          dyn_string(dyn_.rpath.value, report, FindingCode::kPathRelative);
      if (path) audit_path_list(*path, /*is_rpath=*/true, report);
    }
    if (dyn_.runpath.present) {
      auto path =
          dyn_string(dyn_.runpath.value, report,
                     FindingCode::kPathRelative);
      if (path) audit_path_list(*path, /*is_rpath=*/false, report);
    }
  }

  // Validates one 8-byte relocation target VA.
  void audit_relr_target(uint64_t target, std::set<uint64_t>* seen,
                         AuditReport& report) {
    uint64_t target_end;
    if (!checked_add_u64(target, 8, &target_end)) {
      err(&report, FindingCode::kRelrWrap,
          "relocation target 8-byte range wraps 64-bit address space",
          target);
      return;
    }
    const ProgramHeader* writable = nullptr;
    for (const auto& ph : phdrs_) {
      if (ph.type != kPtLoad) continue;
      uint64_t mem_end;
      if (!checked_add_u64(ph.vaddr, ph.memsz, &mem_end)) continue;
      if (target < ph.vaddr || target_end > mem_end) continue;
      if ((ph.flags & kPfX) != 0) {
        err(&report, FindingCode::kRelrTargetExecutable,
            "RELR relocation targets an executable (PF_X) segment", target,
            ph.offset, 8);
        return;
      }
      if ((ph.flags & kPfW) != 0) writable = &ph;
    }
    if (writable == nullptr) {
      err(&report, FindingCode::kRelrTargetNonWritable,
          "RELR relocation target is not inside a writable PT_LOAD", target,
          0, 8);
      return;
    }
    if (!seen->insert(target).second) {
      err(&report, FindingCode::kRelrDuplicateTarget,
          "RELR relocates the same virtual address more than once", target,
          0, 8);
    }
  }

  void audit_relr(AuditReport& report) {
    if (!dyn_.relr.present) return;  // no RELR table: nothing to audit

    if (!dyn_.relrent.present || !dyn_.relrsz.present) {
      err(&report, FindingCode::kRelrMissingCompanion,
          "DT_RELR present without DT_RELRENT/DT_RELRSZ",
          dyn_.relr.value);
      return;
    }
    if (dyn_.relrent.value != 8) {
      err(&report, FindingCode::kRelrEntrySize,
          "DT_RELRENT must be 8 for Elf64", dyn_.relr.value, 0,
          dyn_.relrent.value);
      return;
    }
    uint64_t table_va = dyn_.relr.value;
    uint64_t table_size = dyn_.relrsz.value;
    if (table_size == 0 || table_size % 8 != 0) {
      err(&report, FindingCode::kRelrSizeAlignment,
          "DT_RELRSZ must be a non-zero multiple of 8", table_va, 0,
          table_size);
      return;
    }
    uint64_t table_end;
    if (!checked_add_u64(table_va, table_size, &table_end)) {
      err(&report, FindingCode::kRelrWrap,
          "DT_RELR virtual range wraps 64-bit address space", table_va, 0,
          table_size);
      return;
    }
    const ProgramHeader* holder = load_for_va(table_va);
    uint64_t holder_end = 0;
    if (holder == nullptr || (holder->flags & kPfR) == 0 ||
        holder->vaddr > table_va ||
        !checked_add_u64(holder->vaddr, holder->memsz, &holder_end) ||
        table_end > holder_end) {
      err(&report, FindingCode::kRelrTableUnmapped,
          "DT_RELR table is not fully inside a readable PT_LOAD", table_va,
          0, table_size);
      return;
    }
    uint64_t table_file;
    if (!va_to_file(table_va, table_size, &table_file)) {
      err(&report, FindingCode::kRelrTableUnmapped,
          "DT_RELR table is not backed by file contents", table_va, 0,
          table_size);
      return;
    }
    uint64_t count = table_size / 8;
    bool have_base = false;
    uint64_t where = 0;
    std::set<uint64_t> seen;

    for (uint64_t i = 0; i < count; ++i) {
      uint64_t entry = load_le64(
          image_.ptr(static_cast<std::size_t>(table_file + i * 8)));

      if ((entry & 1u) == 0) {
        // Address entry: establishes a new base address.
        where = entry;
        if ((where & 7u) != 0) {
          err(&report, FindingCode::kRelrUnalignedBase,
              "RELR base address is not 8-byte aligned", where);
          return;
        }
        audit_relr_target(where, &seen, report);
        uint64_t next;
        if (!checked_add_u64(where, 8, &next)) {
          err(&report, FindingCode::kRelrWrap,
              "RELR cursor wraps 64-bit address space after address entry",
              where);
          return;
        }
        where = next;
        have_base = true;
      } else {
        // Bitmap entry: requires a preceding address entry.
        if (!have_base) {
          err(&report, FindingCode::kRelrLeaderBitmap,
              "first RELR entry is a bitmap with no base address", entry);
          return;
        }
        for (uint32_t bit = 1; bit <= 63; ++bit) {
          if ((entry & (uint64_t{1} << bit)) == 0) continue;
          uint64_t offset8 = static_cast<uint64_t>(bit - 1u) * 8u;
          uint64_t target;
          if (!checked_add_u64(where, offset8, &target)) {
            err(&report, FindingCode::kRelrWrap,
                "RELR bitmap target wraps 64-bit address space", where);
            return;
          }
          audit_relr_target(target, &seen, report);
        }
        constexpr uint64_t kBitmapAdvance = 63u * 8u;  // 504 bytes
        uint64_t next;
        if (!checked_add_u64(where, kBitmapAdvance, &next)) {
          err(&report, FindingCode::kRelrWrap,
              "RELR cursor wraps 64-bit address space after bitmap", where);
          return;
        }
        where = next;
      }
    }
  }

  const ProgramHeader* find_phdr(uint32_t type) const {
    for (const auto& ph : phdrs_) {
      if (ph.type == type) return &ph;
    }
    return nullptr;
  }

  const SectionHeader* find_section(const char* name) const {
    for (const auto& sh : shdrs_) {
      if (sh.type != kShtProgbits) continue;
      if (std::strcmp(section_name(sh), name) == 0) return &sh;
    }
    return nullptr;
  }

  // Verifies that [va, va+size) is mapped and fully inside the RELRO segment.
  // Reports the precise exposed VA / file offset / byte count otherwise.
  void check_relro_region(const RelroRegion& region,
                          const ProgramHeader& relro, AuditReport& report) {
    if (region.size == 0) return;
    uint64_t region_end;
    if (!checked_add_u64(region.va, region.size, &region_end)) {
      err(&report, FindingCode::kElfRegionUnmapped,
          std::string(region.name) + " VA range wraps 64-bit space",
          region.va, 0, region.size);
      return;
    }
    uint64_t relro_end;
    if (!checked_add_u64(relro.vaddr, relro.memsz, &relro_end)) {
      err(&report, FindingCode::kElfRegionUnmapped,
          "PT_GNU_RELRO range wraps 64-bit space", relro.vaddr,
          relro.offset, relro.memsz);
      return;
    }
    uint64_t file_off = 0;
    if (!va_to_file(region.va, region.size, &file_off)) {
      err(&report, FindingCode::kElfRegionUnmapped,
          std::string(region.name) + " is not backed by a PT_LOAD",
          region.va, 0, region.size);
      return;
    }
    if (region.va >= relro.vaddr && region_end <= relro_end) return;

    // Exposed sub-ranges: prefix before RELRO and suffix after it.
    if (region.va < relro.vaddr) {
      uint64_t gap_va = region.va;
      uint64_t gap_end = (region_end <= relro.vaddr) ? region_end
                                                      : relro.vaddr;
      uint64_t gap_size = gap_end - gap_va;
      err(&report, region.gap_code,
          std::string(region.name) +
              " is partially exposed before PT_GNU_RELRO",
          gap_va, file_off, gap_size);
    }
    if (region_end > relro_end) {
      uint64_t gap_va = (region.va >= relro_end) ? region.va : relro_end;
      uint64_t gap_size = region_end - gap_va;
      uint64_t gap_off = file_off + (gap_va - region.va);
      err(&report, region.gap_code,
          std::string(region.name) +
              " is partially exposed after PT_GNU_RELRO",
          gap_va, gap_off, gap_size);
    }
  }

  void audit_relro(AuditReport& report) {
    const ProgramHeader* relro = find_phdr(kPtGnuRelro);
    if (relro == nullptr) {
      err(&report, FindingCode::kRelroMissing,
          "object has no PT_GNU_RELRO segment");
      return;
    }
    uint64_t range_end;
    if (!checked_add_u64(relro->vaddr, relro->memsz, &range_end) ||
        !checked_add_u64(relro->offset, relro->filesz, &range_end)) {
      err(&report, FindingCode::kElfSegmentOverflow,
          "PT_GNU_RELRO range wraps 64-bit space", relro->vaddr,
          relro->offset);
      return;
    }

    std::vector<RelroRegion> regions;
    if (dynamic_phdr_ != nullptr && dynamic_phdr_->memsz > 0) {
      regions.push_back({".dynamic", FindingCode::kRelroGapDynamic,
                         dynamic_phdr_->vaddr, dynamic_phdr_->memsz});
    }
    if (dyn_.init_array.present && dyn_.init_arraysz.present &&
        dyn_.init_arraysz.value > 0) {
      regions.push_back({".init_array",
                         FindingCode::kRelroGapInitArray,
                         dyn_.init_array.value,
                         dyn_.init_arraysz.value});
    }
    if (dyn_.fini_array.present && dyn_.fini_arraysz.present &&
        dyn_.fini_arraysz.value > 0) {
      regions.push_back({".fini_array",
                         FindingCode::kRelroGapFiniArray,
                         dyn_.fini_array.value,
                         dyn_.fini_arraysz.value});
    }

    if (full_relro_) {
      const SectionHeader* got = find_section(".got");
      const SectionHeader* got_plt = find_section(".got.plt");
      if (got != nullptr && got->size > 0) {
        regions.push_back({".got", FindingCode::kRelroGapGot, got->addr,
                           got->size});
      }
      if (got_plt != nullptr && got_plt->size > 0) {
        regions.push_back({".got.plt", FindingCode::kRelroGapGotPlt,
                           got_plt->addr, got_plt->size});
      }
      if (got == nullptr && got_plt == nullptr && dyn_.pltgot.present) {
        // No section headers: fall back to the DT_PLTGOT pointer cell.
        regions.push_back({".got.plt", FindingCode::kRelroGapGotPlt,
                           dyn_.pltgot.value, 8});
      }
    }

    for (const auto& region : regions) {
      check_relro_region(region, *relro, report);
    }
  }

  static void finalize(AuditReport& report) {
    for (const auto& f : report.findings) {
      if (f.severity == Severity::kError) report.has_error = true;
      if (f.severity == Severity::kWarning) report.has_warning = true;
    }
    report.ok = !report.has_error;
  }
};

}  // namespace

const Finding* AuditReport::find(FindingCode code) const {
  for (const auto& f : findings) {
    if (f.code == code) return &f;
  }
  return nullptr;
}

AuditReport audit_elf(const uint8_t* data, std::size_t size,
                      const AuditOptions& options) {
  if (data == nullptr || size == 0) {
    AuditReport report;
    report.ok = false;
    report.has_error = true;
    Finding f;
    f.code = FindingCode::kElfTruncated;
    f.severity = Severity::kError;
    f.message = "empty or null ELF image";
    report.findings.push_back(std::move(f));
    return report;
  }
  Auditor auditor(data, size, options);
  return auditor.run();
}

AuditReport audit_file(const std::string& path,
                       const AuditOptions& options) {
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in) {
    AuditReport report;
    report.ok = false;
    report.has_error = true;
    Finding f;
    f.code = FindingCode::kFileOpenFailed;
    f.severity = Severity::kError;
    f.message = "failed to open file: " + path;
    report.findings.push_back(std::move(f));
    return report;
  }
  std::streamoff len = in.tellg();
  if (len < 0) {
    AuditReport report;
    report.ok = false;
    report.has_error = true;
    Finding f;
    f.code = FindingCode::kFileOpenFailed;
    f.severity = Severity::kError;
    f.message = "failed to determine file size: " + path;
    report.findings.push_back(std::move(f));
    return report;
  }
  in.seekg(0);
  std::vector<uint8_t> buffer(static_cast<std::size_t>(len));
  if (len > 0 && !in.read(reinterpret_cast<char*>(buffer.data()), len)) {
    AuditReport report;
    report.ok = false;
    report.has_error = true;
    Finding f;
    f.code = FindingCode::kFileOpenFailed;
    f.severity = Severity::kError;
    f.message = "failed to read file: " + path;
    report.findings.push_back(std::move(f));
    return report;
  }
  return audit_elf(buffer.data(), buffer.size(), options);
}
}  // namespace elfsec
