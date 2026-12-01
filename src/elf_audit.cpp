// gsb-elf-audit: zero-dependency ELF64 dynamic-linking security auditor.
// See include/gsb/elf_audit.hpp for the public API and threat model.

#include "gsb/elf_audit.hpp"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace gsb::elfaudit {

namespace {

// ---------------------------------------------------------------------------
// ELF64 constants (System V gABI / Linux extensions)
// ---------------------------------------------------------------------------
constexpr std::uint8_t kElfMagic0 = 0x7f;
constexpr std::uint8_t kElfClass64 = 2;
constexpr std::uint8_t kElfDataLittle = 1;
constexpr std::uint8_t kElfDataBig = 2;
constexpr std::uint8_t kElfVersionCurrent = 1;

constexpr std::uint16_t kEtDyn = 3;

constexpr std::uint32_t kPtLoad = 1;
constexpr std::uint32_t kPtDynamic = 2;
constexpr std::uint32_t kPtInterp = 3;
constexpr std::uint32_t kPtGnuRelro = 0x6474e552U;

constexpr std::uint32_t kShtStrtab = 3;
constexpr std::uint32_t kShtDynsym = 11;
constexpr std::uint32_t kShtGnuVersym = 0x6fffffffU;
constexpr std::uint32_t kShtGnuVerneed = 0x6ffffffeU;
constexpr std::uint32_t kShtNobits = 8;

constexpr std::uint16_t kShnUndef = 0;
constexpr std::uint16_t kShnXindex = 0xffffU;

constexpr std::uint16_t kVerNdxLocal = 0;
constexpr std::uint16_t kVerNdxGlobal = 1;
constexpr std::uint16_t kVerIndexMask = 0x7fffU;

constexpr std::int64_t kDtNull = 0;
constexpr std::int64_t kDtNeeded = 1;
constexpr std::int64_t kDtStrtab = 5;
constexpr std::int64_t kDtSymtab = 6;
constexpr std::int64_t kDtStrsz = 10;
constexpr std::int64_t kDtSoname = 14;
constexpr std::int64_t kDtRpath = 15;
constexpr std::int64_t kDtBindNow = 24;
constexpr std::int64_t kDtInitArray = 25;
constexpr std::int64_t kDtInitArraySz = 27;
constexpr std::int64_t kDtRunpath = 29;
constexpr std::int64_t kDtFlags = 30;
constexpr std::int64_t kDtVersym = 0x6ffffff0LL;
constexpr std::int64_t kDtAudit = 0x6ffffefcLL;
constexpr std::int64_t kDtDepAudit = 0x6ffffefbLL;
constexpr std::int64_t kDtFlags1 = 0x6ffffffbLL;
constexpr std::int64_t kDtVerneed = 0x6ffffffeLL;

constexpr std::uint64_t kDfBindNow = 0x8ULL;
constexpr std::uint64_t kDf1Now = 0x1ULL;

constexpr std::uint64_t kEhdr64Size = 64;
constexpr std::uint64_t kPhdr64Size = 56;
constexpr std::uint64_t kShdr64Size = 64;
constexpr std::uint64_t kDyn64Size = 16;
constexpr std::uint64_t kSym64Size = 24;
constexpr std::uint64_t kVerneedSize = 16;
constexpr std::uint64_t kVernauxSize = 16;

constexpr std::uint64_t kMaxChainHops = 100000;

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------
bool checkedAdd(std::uint64_t a, std::uint64_t b, std::uint64_t& out) {
  if (a > std::numeric_limits<std::uint64_t>::max() - b) {
    return false;
  }
  out = a + b;
  return true;
}

bool checkedMul(std::uint64_t a, std::uint64_t b, std::uint64_t& out) {
  if (b != 0 && a > std::numeric_limits<std::uint64_t>::max() / b) {
    return false;
  }
  out = a * b;
  return true;
}

std::string toDec(std::uint64_t value) { return std::to_string(value); }

std::string toHex(std::uint64_t value) {
  std::ostringstream stream;
  stream << "0x" << std::hex << value;
  return stream.str();
}

bool startsWith(const std::string& value, const std::string& prefix) {
  return value.size() >= prefix.size() &&
         value.compare(0, prefix.size(), prefix) == 0;
}

bool containsString(const std::vector<std::string>& values,
                   const std::string& wanted) {
  return std::find(values.begin(), values.end(), wanted) != values.end();
}

// Split on a single separator while preserving empty segments (so that ":"
// and "/tmp:." retain the empty / "." components the policy must reject).
std::vector<std::string> splitPreservingEmpty(const std::string& value,
                                             char separator) {
  std::vector<std::string> parts;
  std::size_t start = 0;
  while (true) {
    const std::size_t pos = value.find(separator, start);
    if (pos == std::string::npos) {
      parts.push_back(value.substr(start));
      break;
    }
    parts.push_back(value.substr(start, pos - start));
    start = pos + 1;
  }
  return parts;
}

class ParseError : public std::runtime_error {
 public:
  Rule rule;
  ParseError(Rule errorRule, const std::string& message)
      : std::runtime_error(message), rule(errorRule) {}
};

// Bounds-checked, endian-aware read-only view over the raw image. Every access
// is validated; `boundsRule` labels the context for the top-level handler.
class Reader {
 public:
  Reader(const std::uint8_t* data, std::size_t size, bool bigEndian)
      : data_(data),
        size_(static_cast<std::uint64_t>(size)),
        bigEndian_(bigEndian) {}

  Rule boundsRule = Rule::ElfHeaderInvalid;

  std::uint64_t size() const { return size_; }

  bool inRange(std::uint64_t offset, std::uint64_t length) const {
    if (offset > size_) {
      return false;
    }
    return length <= size_ - offset;
  }

  std::uint8_t u8(std::uint64_t offset) const {
    check(offset, 1);
    return data_[static_cast<std::size_t>(offset)];
  }

  std::uint16_t u16(std::uint64_t offset) const {
    check(offset, 2);
    const std::uint16_t b0 = data_[static_cast<std::size_t>(offset)];
    const std::uint16_t b1 = data_[static_cast<std::size_t>(offset + 1)];
    if (bigEndian_) {
      return static_cast<std::uint16_t>((b0 << 8) | b1);
    }
    return static_cast<std::uint16_t>(b0 | (b1 << 8));
  }

  std::uint32_t u32(std::uint64_t offset) const {
    check(offset, 4);
    const std::uint32_t b0 = data_[static_cast<std::size_t>(offset)];
    const std::uint32_t b1 = data_[static_cast<std::size_t>(offset + 1)];
    const std::uint32_t b2 = data_[static_cast<std::size_t>(offset + 2)];
    const std::uint32_t b3 = data_[static_cast<std::size_t>(offset + 3)];
    if (bigEndian_) {
      return (b0 << 24) | (b1 << 16) | (b2 << 8) | b3;
    }
    return b0 | (b1 << 8) | (b2 << 16) | (b3 << 24);
  }

  std::uint64_t u64(std::uint64_t offset) const {
    check(offset, 8);
    std::uint64_t value = 0;
    for (int i = 0; i < 8; ++i) {
      const std::uint64_t byte =
          data_[static_cast<std::size_t>(offset + static_cast<std::uint64_t>(i))];
      const int shift = bigEndian_ ? (7 - i) * 8 : i * 8;
      value |= byte << shift;
    }
    return value;
  }

  std::int64_t s64(std::uint64_t offset) const {
    return static_cast<std::int64_t>(u64(offset));
  }

  // Read a NUL-terminated string starting at `offset`; the terminator must
  // lie within [offset, offset + limit) and inside the file. Returns
  // std::nullopt when the string is unterminated or the range is invalid.
  std::optional<std::string> cstrBounded(std::uint64_t offset,
                                          std::uint64_t limit) const {
    if (!inRange(offset, 1)) {
      return std::nullopt;
    }
    std::uint64_t scanEnd = 0;
    if (!checkedAdd(offset, limit, scanEnd)) {
      return std::nullopt;
    }
    if (scanEnd > size_) {
      scanEnd = size_;
    }
    std::uint64_t cursor = offset;
    while (cursor < scanEnd) {
      if (data_[static_cast<std::size_t>(cursor)] == 0) {
        return std::string(
            reinterpret_cast<const char*>(
                data_ + static_cast<std::size_t>(offset)),
            static_cast<std::size_t>(cursor - offset));
      }
      ++cursor;
    }
    return std::nullopt;
  }

 private:
  void check(std::uint64_t offset, std::uint64_t length) const {
    if (!inRange(offset, length)) {
      throw ParseError(boundsRule,
                       "ELF read at offset " + toHex(offset) + " length " +
                           toDec(length) + " is outside the image of size " +
                           toDec(size_));
    }
  }

  const std::uint8_t* data_;
  std::uint64_t size_;
  bool bigEndian_;
};

struct SymbolInfo {
  std::uint64_t index = 0;
  std::string name;
  std::uint8_t info = 0;
  std::uint8_t other = 0;
  std::uint16_t shndx = 0;
  std::uint64_t value = 0;
  std::uint64_t size = 0;
};

enum class SegmentClass { Ok, Empty, Relative, ParentTraversal, WorldWritable };

// Classify one colon-separated search-path segment.
SegmentClass classifySearchSegment(const std::string& segment,
                                   const std::vector<std::string>& writableDirs) {
  if (segment.empty()) {
    return SegmentClass::Empty;
  }
  const std::vector<std::string> components =
      splitPreservingEmpty(segment, '/');
  for (const std::string& component : components) {
    if (component == "..") {
      return SegmentClass::ParentTraversal;
    }
  }
  if (segment[0] == '/') {
    for (const std::string& dir : writableDirs) {
      if (segment == dir || startsWith(segment, dir + "/")) {
        return SegmentClass::WorldWritable;
      }
    }
    return SegmentClass::Ok;
  }
  // Loader-provided origin variables are the controlled exception, provided
  // no ".." component was found above.
  if (startsWith(segment, "$ORIGIN") || startsWith(segment, "${ORIGIN}")) {
    const std::string suffix =
        startsWith(segment, "${ORIGIN}") ? segment.substr(9) : segment.substr(7);
    if (suffix.empty() || suffix[0] == '/') {
      return SegmentClass::Ok;
    }
  }
  return SegmentClass::Relative;
}

bool isTrustedLoaderPath(const std::string& path) {
  static const std::vector<std::string> kTrustedPrefixes = {
      "/lib/", "/lib64/", "/usr/lib/", "/usr/lib64/", "/usr/local/lib/"};
  const std::size_t slash = path.rfind('/');
  const std::string base =
      (slash == std::string::npos) ? path : path.substr(slash + 1);
  bool trustedPrefix = false;
  for (const std::string& prefix : kTrustedPrefixes) {
    if (startsWith(path, prefix)) {
      trustedPrefix = true;
      break;
    }
  }
  const bool knownLoaderName =
      startsWith(base, "ld-linux") || startsWith(base, "ld-musl-") ||
      base == "ld.so" || base == "ld-elf.so.1";
  return trustedPrefix && knownLoaderName;
}

// ---------------------------------------------------------------------------
// Auditor
// ---------------------------------------------------------------------------
class Auditor {
 public:
  AuditReport run(const std::uint8_t* data, std::size_t size,
                  const AuditOptions& options) {
    options_ = options;
    base_ = data;
    length_ = size;
    report_ = AuditReport{};

    try {
      parseIdentification();
      Reader reader(base_, length_, report_.elf.encoding == kElfDataBig);
      parseElfHeader(reader);
      parseProgramHeaders(reader);
      parseSectionHeaders(reader);
      parseDynamic(reader);
      loadDynamicStrings(reader);
      parseDynsym(reader);
      validateDynamicPointers();
      auditSearchPaths();
      auditInterpreter(reader);
      auditAuditModules();
      auditHardening();
      auditVersions(reader);
      report_.parseOk = true;
      finalizeVerdict();
    } catch (const ParseError& error) {
      report_.parseOk = false;
      report_.parseError = error.what();
      const Rule rule =
          error.rule == Rule::None ? Rule::ElfHeaderInvalid : error.rule;
      addFinding(rule, Severity::Critical, true, error.what());
      report_.verdict = Verdict::Deny;
    } catch (const std::exception& error) {
      report_.parseOk = false;
      report_.parseError = error.what();
      addFinding(Rule::ElfHeaderInvalid, Severity::Critical, true,
                 std::string("unexpected parse failure: ") + error.what());
      report_.verdict = Verdict::Deny;
    }
    return report_;
  }

 private:
  AuditOptions options_;
  AuditReport report_;
  const std::uint8_t* base_ = nullptr;
  std::size_t length_ = 0;

  std::size_t dynamicPhIndex_ = std::numeric_limits<std::size_t>::max();
  std::size_t interpPhIndex_ = std::numeric_limits<std::size_t>::max();
  std::size_t relroPhIndex_ = std::numeric_limits<std::size_t>::max();

  const SectionInfo* dynstrSection_ = nullptr;
  const SectionInfo* dynsymSection_ = nullptr;

  std::uint64_t dynstrOffset_ = 0;
  std::uint64_t dynstrSize_ = 0;
  std::uint64_t dynsymOffset_ = 0;
  std::uint64_t dynsymSize_ = 0;

  // Raw dynamic-tag pointer / offset state.
  bool hasDtStrtab_ = false;
  std::uint64_t dtStrtab_ = 0;
  bool hasDtSymtab_ = false;
  std::uint64_t dtSymtab_ = 0;
  bool hasDtStrsz_ = false;
  std::uint64_t dtStrsz_ = 0;
  bool hasDtVersym_ = false;
  std::uint64_t dtVersym_ = 0;
  bool hasDtVerneed_ = false;
  std::uint64_t dtVerneed_ = 0;

  std::vector<std::uint64_t> neededOffsets_;
  std::vector<std::uint64_t> rpathOffsets_;
  std::vector<std::uint64_t> runpathOffsets_;
  std::vector<std::uint64_t> auditOffsets_;
  std::vector<std::uint64_t> deauditOffsets_;
  bool hasSonameOffset_ = false;
  std::uint64_t sonameOffset_ = 0;

  std::vector<SymbolInfo> symbols_;
  std::map<std::uint16_t, std::string> verneedVersionNames_;

  ElfInfo& elf() { return report_.elf; }

  void addFinding(Rule rule, Severity severity, bool blocking,
                  const std::string& message, const std::string& target = "",
                  std::uint64_t offset = 0) {
    Finding finding;
    finding.rule = rule;
    finding.severity = severity;
    finding.blocking = blocking;
    finding.code = ruleCode(rule);
    finding.message = message;
    finding.target = target;
    finding.offset = offset;
    report_.findings.push_back(std::move(finding));
  }

  const ProgramHeader* programHeader(std::uint32_t type) const {
    for (const ProgramHeader& ph : report_.elf.programHeaders) {
      if (ph.type == type) {
        return &ph;
      }
    }
    return nullptr;
  }

  const SectionInfo* findSectionByName(const std::string& name) const {
    for (const SectionInfo& section : report_.elf.sections) {
      if (section.name == name) {
        return &section;
      }
    }
    return nullptr;
  }

  const SectionInfo* findSectionByType(std::uint32_t type) const {
    for (const SectionInfo& section : report_.elf.sections) {
      if (section.type == type) {
        return &section;
      }
    }
    return nullptr;
  }

  // Translate a virtual address to a file offset using PT_LOAD mappings.
  std::optional<std::uint64_t> vaddrToOffset(std::uint64_t vaddr) const {
    for (const ProgramHeader& ph : report_.elf.programHeaders) {
      if (ph.type != kPtLoad) {
        continue;
      }
      std::uint64_t spanEnd = 0;
      if (!checkedAdd(ph.vaddr, ph.filesz, spanEnd)) {
        continue;
      }
      if (vaddr >= ph.vaddr && vaddr < spanEnd) {
        return ph.offset + (vaddr - ph.vaddr);
      }
    }
    return std::nullopt;
  }

  std::optional<std::string> resolveDynString(std::uint64_t nameOffset,
                                              const Reader& reader) const {
    if (nameOffset >= dynstrSize_) {
      return std::nullopt;
    }
    const std::uint64_t start = dynstrOffset_ + nameOffset;
    return reader.cstrBounded(start, dynstrSize_ - nameOffset);
  }

  void parseIdentification() {
    if (length_ < 16) {
      throw ParseError(Rule::IdentTruncated,
                       "ELF identification block truncated: need at least 16 "
                       "bytes, got " +
                           toDec(length_));
    }
    if (base_[0] != kElfMagic0 || base_[1] != 'E' || base_[2] != 'L' ||
        base_[3] != 'F') {
      throw ParseError(Rule::MagicMismatch,
                       "bad ELF magic bytes (expected 7f 45 4c 46)");
    }
    const std::uint8_t klass = base_[4];
    if (klass != kElfClass64) {
      throw ParseError(Rule::NotElf64,
                       "only ELF64 (EI_CLASS=2) images are supported; "
                       "EI_CLASS=" +
                           toDec(klass));
    }
    const std::uint8_t encoding = base_[5];
    if (encoding != kElfDataLittle && encoding != kElfDataBig) {
      throw ParseError(Rule::InvalidEncoding,
                       "invalid EI_DATA encoding byte: " + toDec(encoding));
    }
    if (base_[6] != kElfVersionCurrent) {
      throw ParseError(Rule::InvalidElfVersion,
                       "unsupported ELF version (EI_VERSION=" +
                           toDec(static_cast<std::uint32_t>(base_[6])) + ")");
    }
    elf().elfClass = klass;
    elf().encoding = encoding;
    elf().version = kElfVersionCurrent;
  }

  void parseElfHeader(Reader& reader) {
    ElfInfo& info = elf();
    reader.boundsRule = Rule::ElfHeaderInvalid;
    const std::uint16_t ehsize = reader.u16(52);
    info.type = reader.u16(16);
    info.machine = reader.u16(18);
    info.version = reader.u32(20);
    info.entry = reader.u64(24);
    info.phoff = reader.u64(32);
    info.shoff = reader.u64(40);
    info.phentsize = reader.u16(54);
    info.phnum = reader.u16(56);
    info.shentsize = reader.u16(58);
    info.shnum = reader.u16(60);
    info.shstrndx = reader.u16(62);
    info.isPie = (info.type == kEtDyn);

    if (ehsize < kEhdr64Size) {
      throw ParseError(Rule::ElfHeaderInvalid,
                       "e_ehsize=" + toDec(ehsize) + " is smaller than the "
                       "ELF64 header size (64)");
    }
    if (info.phnum != 0 && info.phentsize != kPhdr64Size) {
      throw ParseError(Rule::ElfHeaderInvalid,
                       "e_phentsize=" + toDec(info.phentsize) +
                           " is not the ELF64 Phdr size (56)");
    }
    if (info.shnum != 0 && info.shentsize != kShdr64Size) {
      throw ParseError(Rule::ElfHeaderInvalid,
                       "e_shentsize=" + toDec(info.shentsize) +
                           " is not the ELF64 Shdr size (64)");
    }
    if (info.phnum != 0 && info.phoff < kEhdr64Size) {
      throw ParseError(Rule::ProgramHeaderTableOutOfBounds,
                       "e_phoff=" + toHex(info.phoff) +
                           " overlaps the ELF header");
    }

    std::uint64_t phTableBytes = 0;
    if (info.phnum != 0) {
      if (!checkedMul(static_cast<std::uint64_t>(info.phnum),
                      static_cast<std::uint64_t>(info.phentsize),
                      phTableBytes) ||
          !reader.inRange(info.phoff, phTableBytes)) {
        throw ParseError(Rule::ProgramHeaderTableOutOfBounds,
                         "program header table [" + toHex(info.phoff) +
                             ", +" + toDec(phTableBytes) +
                             ") exceeds the image boundary");
      }
    }
    std::uint64_t shTableBytes = 0;
    if (info.shnum != 0 && info.shoff != 0) {
      if (!checkedMul(static_cast<std::uint64_t>(info.shnum),
                      static_cast<std::uint64_t>(info.shentsize),
                      shTableBytes) ||
          !reader.inRange(info.shoff, shTableBytes)) {
        throw ParseError(Rule::SectionHeaderTableOutOfBounds,
                         "section header table [" + toHex(info.shoff) +
                             ", +" + toDec(shTableBytes) +
                             ") exceeds the image boundary");
      }
    }
  }

  void parseProgramHeaders(Reader& reader) {
    const ElfInfo& info = elf();
    for (std::uint64_t i = 0; i < static_cast<std::uint64_t>(info.phnum); ++i) {
      const std::uint64_t offset =
          info.phoff + i * static_cast<std::uint64_t>(kPhdr64Size);
      reader.boundsRule = Rule::ProgramHeaderEntryOutOfBounds;
      ProgramHeader ph;
      ph.type = reader.u32(offset + 0);
      ph.flags = reader.u32(offset + 4);
      ph.offset = reader.u64(offset + 8);
      ph.vaddr = reader.u64(offset + 16);
      ph.paddr = reader.u64(offset + 24);
      ph.filesz = reader.u64(offset + 32);
      ph.memsz = reader.u64(offset + 40);
      ph.align = reader.u64(offset + 48);

      std::uint64_t fileEnd = 0;
      if (!checkedAdd(ph.offset, ph.filesz, fileEnd) ||
          fileEnd > reader.size()) {
        throw ParseError(Rule::ProgramHeaderEntryOutOfBounds,
                         "program header #" + toDec(i) +
                         " file range [" + toHex(ph.offset) + ", " +
                             toHex(fileEnd) + ") is outside the image of size " +
                             toDec(reader.size()));
      }

      const std::size_t index = report_.elf.programHeaders.size();
      report_.elf.programHeaders.push_back(ph);
      if (ph.type == kPtDynamic && dynamicPhIndex_ ==
                                       std::numeric_limits<std::size_t>::max()) {
        dynamicPhIndex_ = index;
      } else if (ph.type == kPtInterp && interpPhIndex_ ==
                                              std::numeric_limits<std::size_t>::max()) {
        interpPhIndex_ = index;
      } else if (ph.type == kPtGnuRelro && relroPhIndex_ ==
                                                   std::numeric_limits<std::size_t>::max()) {
        relroPhIndex_ = index;
      }
    }
  }

  void parseSectionHeaders(Reader& reader) {
    ElfInfo& info = elf();
    // No section header table (valid for some stripped/raw images). Extended
    // numbering (e_shnum == 0) with a non-zero e_shoff is handled below.
    if (info.shoff == 0) {
      return;
    }

    std::uint64_t count = static_cast<std::uint64_t>(info.shnum);
    std::uint64_t nameSectionIndex = static_cast<std::uint64_t>(info.shstrndx);

    // Extended section numbering: e_shnum == 0 -> real count in shdr[0].sh_size;
    // e_shstrndx == SHN_XINDEX -> real index in shdr[0].sh_link.
    if (info.shoff != 0 && count == 0) {
      reader.boundsRule = Rule::SectionHeaderEntryOutOfBounds;
      if (!reader.inRange(info.shoff, kShdr64Size)) {
        throw ParseError(Rule::SectionHeaderTableOutOfBounds,
                         "section header 0 (extended count) is out of bounds");
      }
      count = reader.u64(info.shoff + 32);
    }
    if (info.shoff != 0 && nameSectionIndex == kShnXindex) {
      reader.boundsRule = Rule::SectionHeaderEntryOutOfBounds;
      if (!reader.inRange(info.shoff, kShdr64Size)) {
        throw ParseError(Rule::SectionHeaderTableOutOfBounds,
                         "section header 0 (extended shstrndx) is out of bounds");
      }
      nameSectionIndex = reader.u32(info.shoff + 40);
    }

    std::uint64_t tableBytes = 0;
    if (!checkedMul(count, kShdr64Size, tableBytes) ||
        !reader.inRange(info.shoff, tableBytes)) {
      throw ParseError(Rule::SectionHeaderTableOutOfBounds,
                       "section header table with " + toDec(count) +
                           " entries exceeds the image boundary");
    }

    for (std::uint64_t i = 0; i < count; ++i) {
      const std::uint64_t offset = info.shoff + i * kShdr64Size;
      reader.boundsRule = Rule::SectionHeaderEntryOutOfBounds;
      SectionInfo section;
      section.nameOffset = reader.u32(offset + 0);
      section.type = reader.u32(offset + 4);
      section.flags = reader.u64(offset + 8);
      section.addr = reader.u64(offset + 16);
      section.offset = reader.u64(offset + 24);
      section.size = reader.u64(offset + 32);
      section.link = reader.u32(offset + 40);
      section.info = reader.u32(offset + 44);
      section.addralign = reader.u64(offset + 48);
      section.entsize = reader.u64(offset + 56);

      if (section.type != kShtNobits && section.size != 0) {
        std::uint64_t end = 0;
        if (!checkedAdd(section.offset, section.size, end) ||
            end > reader.size()) {
          throw ParseError(Rule::SectionHeaderEntryOutOfBounds,
                           "section #" + toDec(i) + " (" +
                               toDec(section.type) +
                               ") file range is outside the image");
        }
      }
      report_.elf.sections.push_back(std::move(section));
    }

    // Resolve section names through the section-name string table.
    if (nameSectionIndex < report_.elf.sections.size()) {
      const SectionInfo& nameTable =
          report_.elf.sections[static_cast<std::size_t>(nameSectionIndex)];
      if (nameTable.type == kShtStrtab) {
        bool namesComplete = true;
        for (SectionInfo& section : report_.elf.sections) {
          if (section.nameOffset >= nameTable.size) {
            namesComplete = false;
            continue;
          }
          const std::uint64_t start = nameTable.offset + section.nameOffset;
          std::optional<std::string> name =
              reader.cstrBounded(start, nameTable.size - section.nameOffset);
          if (name.has_value()) {
            section.name = std::move(*name);
          } else {
            namesComplete = false;
          }
        }
        if (!namesComplete) {
          addFinding(Rule::SectionNameTableOutOfBounds, Severity::Medium, true,
                     "some section names are not NUL-terminated within "
                     "the section-name string table");
        }
      }
    }

    dynstrSection_ = findSectionByName(".dynstr");
    if (dynstrSection_ == nullptr) {
      dynstrSection_ = findSectionByType(kShtStrtab);
      // Prefer the dynamic-linked string table: the first STRTAB may be
      // .shstrtab; only use a type fallback when a .dynstr-like section exists
      // via DT_STRTAB later. Keep null here and resolve from PT_DYNAMIC.
      if (dynstrSection_ != nullptr &&
          findSectionByName(".shstrtab") == dynstrSection_) {
        dynstrSection_ = nullptr;
      }
    }
    dynsymSection_ = findSectionByName(".dynsym");
    if (dynsymSection_ == nullptr) {
      dynsymSection_ = findSectionByType(kShtDynsym);
    }
  }

  void parseDynamic(Reader& reader) {
    ElfInfo& info = elf();
    if (dynamicPhIndex_ == std::numeric_limits<std::size_t>::max()) {
      info.dynamicPresent = false;
      return;
    }
    info.dynamicPresent = true;
    const ProgramHeader& dynamic =
        report_.elf.programHeaders[dynamicPhIndex_];

    if (dynamic.filesz % kDyn64Size != 0) {
      addFinding(Rule::DynamicEntryTruncated, Severity::High, true,
                 "PT_DYNAMIC p_filesz=" + toDec(dynamic.filesz) +
                     " is not a multiple of the Elf64_Dyn size (16)");
    }
    const std::uint64_t entryCount = dynamic.filesz / kDyn64Size;
    bool sawNull = false;
    for (std::uint64_t i = 0; i < entryCount; ++i) {
      const std::uint64_t offset =
          dynamic.offset + i * kDyn64Size;
      reader.boundsRule = Rule::DynamicEntryTruncated;
      const std::int64_t tag = reader.s64(offset);
      const std::uint64_t value = reader.u64(offset + 8);
      info.dynamic.push_back(DynamicEntry{tag, value});

      if (tag == kDtNull) {
        sawNull = true;
        break;
      }
      switch (tag) {
        case kDtNeeded:
          neededOffsets_.push_back(value);
          break;
        case kDtRpath:
          rpathOffsets_.push_back(value);
          break;
        case kDtRunpath:
          runpathOffsets_.push_back(value);
          break;
        case kDtSoname:
          hasSonameOffset_ = true;
          sonameOffset_ = value;
          break;
        case kDtAudit:
          auditOffsets_.push_back(value);
          break;
        case kDtDepAudit:
          deauditOffsets_.push_back(value);
          break;
        case kDtStrtab:
          hasDtStrtab_ = true;
          dtStrtab_ = value;
          break;
        case kDtSymtab:
          hasDtSymtab_ = true;
          dtSymtab_ = value;
          break;
        case kDtStrsz:
          hasDtStrsz_ = true;
          dtStrsz_ = value;
          break;
        case kDtBindNow:
          info.hasBindNowTag = true;
          break;
        case kDtFlags:
          if ((value & kDfBindNow) != 0) {
            info.hasFlagsBindNow = true;
          }
          break;
        case kDtFlags1:
          if ((value & kDf1Now) != 0) {
            info.hasFlags1Now = true;
          }
          break;
        case kDtInitArray:
          info.hasInitArray = true;
          info.initArrayAddr = value;
          break;
        case kDtInitArraySz:
          info.initArraySize = value;
          info.hasInitArray = true;
          break;
        case kDtVersym:
          hasDtVersym_ = true;
          dtVersym_ = value;
          break;
        case kDtVerneed:
          hasDtVerneed_ = true;
          dtVerneed_ = value;
          break;
        default:
          break;
      }
    }
    if (!sawNull) {
      addFinding(Rule::DynamicTerminatorMissing, Severity::High, true,
                 "PT_DYNAMIC table has no DT_NULL terminator within "
                 "p_filesz; the dynamic linker could read past the table");
    }
  }

  void loadDynamicStrings(const Reader& reader) {
    if (dynstrSection_ != nullptr) {
      dynstrOffset_ = dynstrSection_->offset;
      dynstrSize_ = dynstrSection_->size;
    } else if (hasDtStrtab_) {
      const std::optional<std::uint64_t> offset = vaddrToOffset(dtStrtab_);
      if (!offset.has_value()) {
        addFinding(Rule::DynstrOutOfBounds, Severity::Critical, true,
                   "DT_STRTAB virtual address " + toHex(dtStrtab_) +
                       " is not mapped by any PT_LOAD segment");
        return;
      }
      dynstrOffset_ = *offset;
      dynstrSize_ = hasDtStrsz_ && reader.inRange(dynstrOffset_, dtStrsz_)
                        ? dtStrsz_
                        : reader.size() - dynstrOffset_;
      if (!reader.inRange(dynstrOffset_, dynstrSize_)) {
        addFinding(Rule::DynstrOutOfBounds, Severity::Critical, true,
                   ".dynstr table range is outside the image boundary");
        return;
      }
    } else {
      return;
    }

    auto fillStrings = [&](const std::vector<std::uint64_t>& offsets,
                           std::vector<std::string>& output,
                           const std::string& tagName) {
      for (std::uint64_t offset : offsets) {
        std::optional<std::string> value = resolveDynString(offset, reader);
        if (!value.has_value()) {
          addFinding(Rule::StringOffsetOutOfBounds, Severity::Critical, true,
                     tagName + " string offset " + toDec(offset) +
                         " is outside .dynstr [0, " + toDec(dynstrSize_) + ")",
                     tagName, dynstrOffset_ + offset);
          continue;
        }
        output.push_back(std::move(*value));
      }
    };

    ElfInfo& info = elf();
    fillStrings(neededOffsets_, info.needed, "DT_NEEDED");
    fillStrings(rpathOffsets_, info.rpath, "DT_RPATH");
    fillStrings(runpathOffsets_, info.runpath, "DT_RUNPATH");
    fillStrings(auditOffsets_, info.audit, "DT_AUDIT");
    fillStrings(deauditOffsets_, info.deaudit, "DT_DEPAUDIT");
    if (hasSonameOffset_) {
      std::optional<std::string> soname =
          resolveDynString(sonameOffset_, reader);
      if (soname.has_value()) {
        info.soname = std::move(*soname);
      } else {
        addFinding(Rule::StringOffsetOutOfBounds, Severity::Critical, true,
                   "DT_SONAME string offset " + toDec(sonameOffset_) +
                       " is outside .dynstr",
                   "DT_SONAME");
      }
    }
  }

  void parseDynsym(Reader& reader) {
    if (dynsymSection_ != nullptr) {
      dynsymOffset_ = dynsymSection_->offset;
      dynsymSize_ = dynsymSection_->size;
    } else if (hasDtSymtab_) {
      const std::optional<std::uint64_t> offset = vaddrToOffset(dtSymtab_);
      if (!offset.has_value()) {
        addFinding(Rule::DynsymOutOfBounds, Severity::Critical, true,
                   "DT_SYMTAB virtual address " + toHex(dtSymtab_) +
                       " is not mapped by any PT_LOAD segment");
        return;
      }
      dynsymOffset_ = *offset;
      dynsymSize_ = reader.size() - dynsymOffset_;
    } else {
      return;
    }

    if (!reader.inRange(dynsymOffset_, dynsymSize_)) {
      throw ParseError(Rule::DynsymOutOfBounds,
                       ".dynsym range is outside the image boundary");
    }
    if (dynsymSize_ % kSym64Size != 0) {
      addFinding(Rule::DynsymOutOfBounds, Severity::High, true,
                 ".dynsym size " + toDec(dynsymSize_) +
                     " is not a multiple of Elf64_Sym size (24)");
    }
    const std::uint64_t count = dynsymSize_ / kSym64Size;
    reader.boundsRule = Rule::DynsymOutOfBounds;
    for (std::uint64_t i = 0; i < count; ++i) {
      const std::uint64_t offset = dynsymOffset_ + i * kSym64Size;
      SymbolInfo symbol;
      symbol.index = i;
      const std::uint32_t nameOffset = reader.u32(offset + 0);
      symbol.info = reader.u8(offset + 4);
      symbol.other = reader.u8(offset + 5);
      symbol.shndx = reader.u16(offset + 6);
      symbol.value = reader.u64(offset + 8);
      symbol.size = reader.u64(offset + 16);
      std::optional<std::string> name =
          resolveDynString(static_cast<std::uint64_t>(nameOffset), reader);
      if (name.has_value()) {
        symbol.name = std::move(*name);
      } else if (nameOffset != 0) {
        addFinding(Rule::StringOffsetOutOfBounds, Severity::High, true,
                   "dynsym[" + toDec(i) + "] st_name offset " +
                       toDec(nameOffset) + " is outside .dynstr",
                   ".dynsym", offset);
      }
      symbols_.push_back(std::move(symbol));
    }
  }

  // Explicitly validate the pointer-valued DT tags that locate the string,
  // symbol and version tables. Section headers are the primary source, but the
  // dynamic tags themselves must also resolve inside a PT_LOAD and the image.
  void validateDynamicPointers() {
    auto checkPointer = [&](bool present, std::uint64_t virtualAddress,
                           std::uint64_t minimumBytes,
                           const std::string& tagName) {
      if (!present) {
        return;
      }
      const std::optional<std::uint64_t> offset =
          vaddrToOffset(virtualAddress);
      if (!offset.has_value()) {
        addFinding(Rule::DynamicPointerOutOfBounds, Severity::Critical, true,
                   tagName + " virtual address " + toHex(virtualAddress) +
                       " is not mapped by any PT_LOAD segment",
                   tagName);
        return;
      }
      std::uint64_t end = 0;
      if (!checkedAdd(*offset, minimumBytes, end) || end > length_) {
        addFinding(Rule::DynamicPointerOutOfBounds, Severity::Critical, true,
                   tagName + " table range at file offset " + toHex(*offset) +
                       " (" + toDec(minimumBytes) + " bytes) is outside the "
                       "image of size " + toDec(length_),
                   tagName, *offset);
      }
    };

    checkPointer(hasDtStrtab_, dtStrtab_,
                 dynstrSize_ != 0 ? dynstrSize_ : kDyn64Size, "DT_STRTAB");
    checkPointer(hasDtSymtab_, dtSymtab_,
                 dynsymSize_ != 0 ? dynsymSize_ : kSym64Size, "DT_SYMTAB");
    checkPointer(hasDtVersym_, dtVersym_,
                 static_cast<std::uint64_t>(symbols_.size()) * 2, "DT_VERSYM");
    checkPointer(hasDtVerneed_, dtVerneed_, kVerneedSize, "DT_VERNEED");
  }

  void auditSearchPathList(const std::vector<std::string>& rawPaths,
                           const std::string& tagName) {
    for (const std::string& raw : rawPaths) {
      const std::vector<std::string> segments =
          splitPreservingEmpty(raw, ':');
      for (const std::string& segment : segments) {
        const SegmentClass classification =
            classifySearchSegment(segment, options_.worldWritableDirs);
        switch (classification) {
          case SegmentClass::Empty:
            addFinding(Rule::RpathEmptySegment, Severity::Critical, true,
                       tagName + " contains an empty path segment (from a "
                                 "leading/trailing/double colon); the dynamic "
                                 "loader resolves it against the current "
                                 "working directory",
                       raw);
            break;
          case SegmentClass::Relative:
            addFinding(Rule::RpathRelativePath, Severity::Critical, true,
                       tagName + " contains a relative path segment '" +
                           segment + "'; an attacker who controls the working "
                                     "directory or a sibling path can inject "
                                     "shared libraries",
                       segment);
            break;
          case SegmentClass::ParentTraversal:
            addFinding(Rule::RpathParentTraversal, Severity::Critical, true,
                       tagName + " contains a '..' parent traversal segment '" +
                           segment + "'; this can escape the controlled "
                                     "$ORIGIN / install prefix",
                       segment);
            break;
          case SegmentClass::WorldWritable:
            addFinding(Rule::RpathWorldWritableDirectory, Severity::Critical,
                       true,
                       tagName + " references the globally writable/untrusted "
                                 "directory '" + segment +
                                 "'; any local user can place a malicious "
                                 "shared library there",
                       segment);
            break;
          case SegmentClass::Ok:
            break;
        }
      }
    }
  }

  void auditSearchPaths() {
    auditSearchPathList(elf().rpath, "DT_RPATH");
    auditSearchPathList(elf().runpath, "DT_RUNPATH");
  }

  void auditInterpreter(Reader& reader) {
    ElfInfo& info = elf();
    if (interpPhIndex_ == std::numeric_limits<std::size_t>::max()) {
      info.interpreterPresent = false;
      return;
    }
    info.interpreterPresent = true;
    const ProgramHeader& interp =
        report_.elf.programHeaders[interpPhIndex_];
    std::optional<std::string> path =
        reader.cstrBounded(interp.offset, interp.filesz);
    if (!path.has_value()) {
      addFinding(Rule::InterpreterUnsafePath, Severity::Critical, true,
                 "PT_INTERP string is missing its NUL terminator inside "
                 "p_filesz=" +
                     toDec(interp.filesz),
                 "<PT_INTERP>", interp.offset);
      return;
    }
    info.interpreter = std::move(*path);
    const std::string& interpreter = info.interpreter;

    if (interpreter.empty()) {
      addFinding(Rule::InterpreterUnsafePath, Severity::Critical, true,
                 "PT_INTERP declares an empty interpreter path", interpreter);
      return;
    }
    if (interpreter[0] != '/') {
      addFinding(Rule::InterpreterUnsafePath, Severity::Critical, true,
                 "PT_INTERP is a relative path ('" + interpreter +
                     "'); the kernel/loader resolution is not anchored to a "
                     "trusted system location",
                 interpreter);
      return;
    }
    for (const std::string& component :
         splitPreservingEmpty(interpreter, '/')) {
      if (component == "..") {
        addFinding(Rule::InterpreterUnsafePath, Severity::Critical, true,
                   "PT_INTERP contains a '..' traversal segment: '" +
                       interpreter + "'",
                   interpreter);
        return;
      }
    }
    for (const std::string& dir : options_.worldWritableDirs) {
      if (interpreter == dir || startsWith(interpreter, dir + "/")) {
        addFinding(Rule::InterpreterUnsafePath, Severity::Critical, true,
                   "PT_INTERP points into a globally writable directory ('" +
                       interpreter + "'); the interpreter itself is a hijack "
                       "target",
                   interpreter);
        return;
      }
    }
    if (containsString(options_.allowedInterpreters, interpreter) ||
        isTrustedLoaderPath(interpreter)) {
      return;
    }
    addFinding(Rule::InterpreterNotAllowed, Severity::Critical, true,
               "PT_INTERP '" + interpreter +
                   "' is not an authorized standard dynamic loader "
                   "(not in the allowed list and not a trusted system "
                   "ld-linux/ld-musl path); possible interpreter tampering",
               interpreter);
  }

  void auditAuditModuleList(const std::vector<std::string>& rawModules,
                            const std::string& tagName) {
    for (const std::string& raw : rawModules) {
      const std::vector<std::string> modules =
          splitPreservingEmpty(raw, ':');
      for (const std::string& module : modules) {
        const SegmentClass classification =
            classifySearchSegment(module, options_.worldWritableDirs);
        if (classification != SegmentClass::Ok) {
          const Rule rule = Rule::AuditModuleUnsafePath;
          addFinding(rule, Severity::Critical, true,
                     tagName + " audit module '" + module +
                         "' uses an unsafe/relative/writable path",
                     module);
        }
        if (!containsString(options_.allowedAuditModules, module)) {
          addFinding(Rule::AuditModuleUnauthorized, Severity::Critical, true,
                     tagName + " audit module '" + module +
                         "' is not present in the authorized audit-module "
                         "allow-list (default policy is zero-trust); audit "
                         "modules run inside the process and are a prime "
                         "hijack vector",
                     module);
        }
      }
    }
  }

  void auditAuditModules() {
    auditAuditModuleList(elf().audit, "DT_AUDIT");
    auditAuditModuleList(elf().deaudit, "DT_DEPAUDIT");
  }

  void auditHardening() {
    ElfInfo& info = elf();
    const bool hardeningBlocking =
        options_.denyOnHardeningGap || options_.privileged;

    const ProgramHeader* relro = programHeader(kPtGnuRelro);
    info.hasGnuRelro = (relro != nullptr);
    if (relro != nullptr) {
      info.relroVaddr = relro->vaddr;
      info.relroFilesz = relro->filesz;
      info.relroOffset = relro->offset;
    }
    const bool nowMarker = info.hasBindNowTag || info.hasFlagsBindNow ||
                           info.hasFlags1Now;
    info.fullRelro = (relro != nullptr) && nowMarker;

    if (relro == nullptr) {
      addFinding(Rule::RelroSegmentMissing, Severity::High, hardeningBlocking,
                 "No PT_GNU_RELRO segment: the .dynamic/.got region is not "
                 "mapped read-only after relocation, leaving GOT entries "
                 "exposed to overwrite attacks",
                 "PT_GNU_RELRO");
    } else if (!nowMarker) {
      addFinding(Rule::BindNowMissing, Severity::High, hardeningBlocking,
                 "PT_GNU_RELRO is present but no immediate-binding marker "
                 "(DT_BIND_NOW / DF_BIND_NOW / DF_1_NOW) is set: this is "
                 "Partial RELRO, so the GOT remains writable for lazy binding "
                 "and can be overwritten",
                 "PT_DYNAMIC");
    }

    if (relro != nullptr) {
      std::uint64_t relroEnd = 0;
      const bool relroRangeValid =
          checkedAdd(relro->vaddr, relro->filesz, relroEnd);
      static const char* const kCoveredSections[] = {
          ".got", ".got.plt", ".dynamic", ".init_array"};
      for (const char* sectionName : kCoveredSections) {
        const SectionInfo* section = findSectionByName(sectionName);
        if (section == nullptr) {
          continue;
        }
        std::uint64_t sectionEnd = 0;
        const bool sectionRangeValid =
            checkedAdd(section->addr, section->size, sectionEnd);
        if (!relroRangeValid || !sectionRangeValid ||
            section->addr < relro->vaddr || sectionEnd > relroEnd) {
          addFinding(Rule::RelroCoverageGap, Severity::High, hardeningBlocking,
                     "PT_GNU_RELRO range " + toHex(relro->vaddr) + ".." +
                         toHex(relroEnd) + " does not fully cover section " +
                         sectionName + " " + toHex(section->addr) + ".." +
                         toHex(sectionEnd) + "; part of the relocation/"
                         "GOT/init metadata stays writable",
                     sectionName, section->offset);
        }
      }
    }

    if (!info.isPie) {
      addFinding(Rule::PieNotEnabled, Severity::Medium, hardeningBlocking,
                 "e_type is not ET_DYN (PIE): the image is a fixed-address "
                 "ET_EXEC (or other type), weakening ASLR-based relocation "
                 "hardening",
                 "e_type", 16);
    }
  }

  void parseVerneedChain(Reader& reader) {
    const SectionInfo* verneedSection = findSectionByName(".gnu.version_r");
    if (verneedSection == nullptr) {
      verneedSection = findSectionByType(kShtGnuVerneed);
    }
    std::uint64_t cursor = 0;
    std::uint64_t sectionEnd = 0;
    if (verneedSection != nullptr) {
      elf().hasVerneed = true;
      cursor = verneedSection->offset;
      if (!checkedAdd(verneedSection->offset, verneedSection->size,
                      sectionEnd)) {
        addFinding(Rule::VerneedChainCorrupt, Severity::Critical, true,
                   ".gnu.version_r section range overflow");
        return;
      }
    } else if (hasDtVerneed_) {
      const std::optional<std::uint64_t> offset = vaddrToOffset(dtVerneed_);
      if (!offset.has_value()) {
        addFinding(Rule::DynamicPointerOutOfBounds, Severity::Critical, true,
                   "DT_VERNEED virtual address " + toHex(dtVerneed_) +
                       " is not mapped by any PT_LOAD segment");
        return;
      }
      elf().hasVerneed = true;
      cursor = *offset;
      sectionEnd = reader.size();
    } else {
      return;
    }

    std::set<std::uint64_t> visitedVerneeds;
    for (std::uint64_t hops = 0; hops < kMaxChainHops; ++hops) {
      if (!reader.inRange(cursor, kVerneedSize) ||
          (verneedSection != nullptr &&
           (cursor < verneedSection->offset ||
            cursor + kVerneedSize > sectionEnd))) {
        addFinding(Rule::VerneedChainCorrupt, Severity::Critical, true,
                   ".gnu.version_r Verneed entry at " + toHex(cursor) +
                       " is out of bounds; version requirement chain is "
                       "corrupted",
                   ".gnu.version_r", cursor);
        return;
      }
      if (!visitedVerneeds.insert(cursor).second) {
        addFinding(Rule::VerneedChainCorrupt, Severity::Critical, true,
                   "cycle detected in DT_VERNEED chain at " + toHex(cursor));
        return;
      }
      reader.boundsRule = Rule::VerneedChainCorrupt;
      const std::uint16_t version = reader.u16(cursor + 0);
      const std::uint16_t auxCount = reader.u16(cursor + 2);
      const std::uint32_t fileOffset = reader.u32(cursor + 4);
      const std::uint32_t auxOffset = reader.u32(cursor + 8);
      const std::uint32_t nextOffset = reader.u32(cursor + 12);

      if (version != 1) {
        addFinding(Rule::VerneedChainCorrupt, Severity::High, true,
                   "Verneed vn_version=" + toDec(version) +
                       " is not the expected value 1");
      }
      std::optional<std::string> neededFile =
          resolveDynString(static_cast<std::uint64_t>(fileOffset), reader);
      if (!neededFile.has_value()) {
        addFinding(Rule::VerneedChainCorrupt, Severity::Critical, true,
                   "Verneed vn_file dynstr offset " +
                       toDec(fileOffset) + " is out of bounds");
      }

      std::uint64_t auxCursor = 0;
      if (!checkedAdd(cursor, static_cast<std::uint64_t>(auxOffset),
                      auxCursor)) {
        addFinding(Rule::VerneedChainCorrupt, Severity::Critical, true,
                   "Verneed vn_aux offset overflow");
        return;
      }
      std::set<std::uint64_t> visitedAux;
      for (std::uint16_t auxIndex = 0; auxIndex < auxCount; ++auxIndex) {
        if (!reader.inRange(auxCursor, kVernauxSize)) {
          addFinding(Rule::VerneedChainCorrupt, Severity::Critical, true,
                     "Vernaux entry at " + toHex(auxCursor) +
                         " is out of bounds");
          return;
        }
        if (!visitedAux.insert(auxCursor).second) {
          addFinding(Rule::VerneedChainCorrupt, Severity::Critical, true,
                     "cycle detected in Vernaux chain at " +
                         toHex(auxCursor));
          return;
        }
        const std::uint16_t other = reader.u16(auxCursor + 6);
        const std::uint32_t nameOffset = reader.u32(auxCursor + 8);
        const std::uint32_t auxNext = reader.u32(auxCursor + 12);
        const std::uint16_t index =
            static_cast<std::uint16_t>(other & kVerIndexMask);
        verneedVersionNames_[index] = "";
        std::optional<std::string> versionName =
            resolveDynString(static_cast<std::uint64_t>(nameOffset), reader);
        if (versionName.has_value()) {
          verneedVersionNames_[index] = std::move(*versionName);
        } else {
          addFinding(Rule::VerneedChainCorrupt, Severity::Critical, true,
                     "Vernaux vna_name dynstr offset " +
                         toDec(nameOffset) + " is out of bounds");
        }
        std::uint64_t nextAux = 0;
        if (!checkedAdd(auxCursor, static_cast<std::uint64_t>(auxNext),
                        nextAux)) {
          addFinding(Rule::VerneedChainCorrupt, Severity::Critical, true,
                     "Vernaux vna_next offset overflow");
          return;
        }
        auxCursor = nextAux;
      }

      if (nextOffset == 0) {
        break;
      }
      std::uint64_t nextVerneed = 0;
      if (!checkedAdd(cursor, static_cast<std::uint64_t>(nextOffset),
                       nextVerneed)) {
        addFinding(Rule::VerneedChainCorrupt, Severity::Critical, true,
                   "Verneed vn_next offset overflow");
        return;
      }
      cursor = nextVerneed;
    }
  }

  void auditVersions(Reader& reader) {
    ElfInfo& info = elf();
    if (symbols_.empty()) {
      return;
    }

    const SectionInfo* versymSection = findSectionByName(".gnu.version");
    if (versymSection == nullptr) {
      versymSection = findSectionByType(kShtGnuVersym);
    }

    std::uint64_t versymOffset = 0;
    std::uint64_t versymCount = 0;
    bool hasVersymTable = false;
    bool versymConsistent = true;

    if (versymSection != nullptr) {
      info.hasVersym = true;
      hasVersymTable = true;
      versymOffset = versymSection->offset;
      versymCount = versymSection->size / 2;
      if (versymSection->size % 2 != 0) {
        addFinding(Rule::VersymTableOutOfBounds, Severity::Critical, true,
                   ".gnu.version size " + toDec(versymSection->size) +
                       " is not a multiple of Elf64_Half (2)");
        versymConsistent = false;
      }
    } else if (hasDtVersym_) {
      const std::optional<std::uint64_t> offset = vaddrToOffset(dtVersym_);
      if (!offset.has_value()) {
        addFinding(Rule::DynamicPointerOutOfBounds, Severity::Critical, true,
                   "DT_VERSYM virtual address " + toHex(dtVersym_) +
                       " is not mapped by any PT_LOAD segment");
        return;
      }
      info.hasVersym = true;
      hasVersymTable = true;
      versymOffset = *offset;
      versymCount = symbols_.size();
      if (!reader.inRange(versymOffset, versymCount * 2)) {
        addFinding(Rule::VersymTableOutOfBounds, Severity::Critical, true,
                   "DT_VERSYM table for " + toDec(versymCount) +
                       " symbols is outside the image boundary");
        versymConsistent = false;
      }
    }

    if (hasVersymTable && versymCount < symbols_.size()) {
      addFinding(Rule::VersymTableOutOfBounds, Severity::Critical, true,
                 ".gnu.version contains " + toDec(versymCount) +
                     " Elf64_Half entries but .dynsym contains " +
                     toDec(symbols_.size()) +
                     " symbols; symbol-version indexing would be out of "
                     "bounds and the linker can bind the wrong version");
      versymConsistent = false;
    }

    if (hasVersymTable) {
      parseVerneedChain(reader);
    }

    for (const std::string& criticalName : options_.criticalSymbols) {
      for (const SymbolInfo& symbol : symbols_) {
        if (symbol.name != criticalName || symbol.shndx != kShnUndef) {
          continue;
        }
        SymbolVersionBinding binding;
        binding.symbol = criticalName;

        if (!hasVersymTable) {
          addFinding(Rule::KeySymbolUnversioned, Severity::Critical, true,
                     "Critical security import '" + criticalName +
                         "' has no .gnu.version / DT_VERSYM table; it is "
                         "unversioned and a same-name malicious shared "
                         "library can preempt it",
                     criticalName);
          info.criticalBindings.push_back(std::move(binding));
          continue;
        }

        if (!versymConsistent || symbol.index >= versymCount) {
          binding.bound = false;
          info.criticalBindings.push_back(std::move(binding));
          continue;
        }

        reader.boundsRule = Rule::VersymTableOutOfBounds;
        const std::uint64_t entryOffset =
            versymOffset + symbol.index * 2;
        const std::uint16_t raw = reader.u16(entryOffset);
        binding.versym = raw;
        binding.versionIndex =
            static_cast<std::uint16_t>(raw & kVerIndexMask);

        if (binding.versionIndex == kVerNdxLocal ||
            binding.versionIndex == kVerNdxGlobal) {
          addFinding(Rule::KeySymbolUnversioned, Severity::Critical, true,
                     "Critical security import '" + criticalName +
                         "' is bound to VER_NDX_GLOBAL/LOCAL (versym=" +
                         toDec(raw) + ", index " +
                         toDec(binding.versionIndex) +
                         "): no real version requirement, so a same-name "
                         "malicious library can hijack the import",
                     criticalName, entryOffset);
          binding.bound = false;
        } else {
          const auto found =
              verneedVersionNames_.find(binding.versionIndex);
          if (found == verneedVersionNames_.end()) {
            addFinding(Rule::VersionIndexOutOfRange, Severity::Critical, true,
                       "Critical symbol '" + criticalName +
                           "' references version index " +
                           toDec(binding.versionIndex) +
                           " (versym=" + toDec(raw) +
                           ") which is not declared by any .gnu.version_r "
                           "Vernaux entry; the version table is corrupted "
                           "and can confuse the dynamic linker",
                       criticalName, entryOffset);
            binding.bound = false;
          } else {
            binding.bound = true;
            binding.versionName = found->second;
          }
        }
        info.criticalBindings.push_back(std::move(binding));
      }
    }
  }

  void finalizeVerdict() {
    bool blocking = false;
    bool hasMediumOrAbove = false;
    for (const Finding& finding : report_.findings) {
      if (finding.blocking) {
        blocking = true;
      }
      if (finding.severity >= Severity::Medium) {
        hasMediumOrAbove = true;
      }
    }
    if (blocking) {
      report_.verdict = Verdict::Deny;
    } else if (hasMediumOrAbove) {
      report_.verdict = Verdict::Warn;
    } else {
      report_.verdict = Verdict::Allow;
    }
  }
};

std::string jsonEscape(const std::string& value) {
  std::string escaped;
  escaped.reserve(value.size() + 8);
  for (char ch : value) {
    const auto byte = static_cast<unsigned char>(ch);
    switch (ch) {
      case '"':
        escaped += "\\\"";
        break;
      case '\\':
        escaped += "\\\\";
        break;
      case '\n':
        escaped += "\\n";
        break;
      case '\r':
        escaped += "\\r";
        break;
      case '\t':
        escaped += "\\t";
        break;
      default:
        if (byte < 0x20U) {
          char buffer[8];
          std::snprintf(buffer, sizeof(buffer), "\\u%04x",
                        static_cast<unsigned int>(byte));
          escaped += buffer;
        } else {
          escaped.push_back(ch);
        }
        break;
    }
  }
  return escaped;
}

std::string jsonString(const std::string& value) {
  return "\"" + jsonEscape(value) + "\"";
}

std::string jsonStringArray(const std::vector<std::string>& values) {
  std::string result = "[";
  for (std::size_t i = 0; i < values.size(); ++i) {
    if (i != 0) {
      result += ",";
    }
    result += jsonString(values[i]);
  }
  result += "]";
  return result;
}

}  // namespace

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------
AuditReport auditBytes(const std::uint8_t* data, std::size_t size,
                       const AuditOptions& options) {
  Auditor auditor;
  return auditor.run(data, size, options);
}

AuditReport auditFile(const std::string& path,
                      const AuditOptions& options) {
  AuditReport failure;
  std::ifstream file(path, std::ios::binary);
  if (!file.is_open()) {
    failure.parseOk = false;
    failure.parseError = "cannot open file: " + path;
    failure.verdict = Verdict::Deny;
    Finding finding;
    finding.rule = Rule::FileReadError;
    finding.severity = Severity::Critical;
    finding.blocking = true;
    finding.code = ruleCode(Rule::FileReadError);
    finding.message = failure.parseError;
    finding.target = path;
    failure.findings.push_back(std::move(finding));
    return failure;
  }
  file.seekg(0, std::ios::end);
  const std::streamoff streamSize = file.tellg();
  if (streamSize < 0 ||
      static_cast<std::uint64_t>(streamSize) >
          static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
    failure.parseOk = false;
    failure.parseError = "cannot determine file size: " + path;
    failure.verdict = Verdict::Deny;
    return failure;
  }
  file.seekg(0, std::ios::beg);
  std::vector<std::uint8_t> buffer(static_cast<std::size_t>(streamSize));
  if (streamSize > 0) {
    file.read(reinterpret_cast<char*>(buffer.data()), streamSize);
    if (!file.good()) {
      failure.parseOk = false;
      failure.parseError = "short read while loading file: " + path;
      failure.verdict = Verdict::Deny;
      return failure;
    }
  }
  return auditBytes(buffer.data(), buffer.size(), options);
}

bool AuditReport::has(Rule rule) const { return find(rule) != nullptr; }

const Finding* AuditReport::find(Rule rule) const {
  for (const Finding& finding : findings) {
    if (finding.rule == rule) {
      return &finding;
    }
  }
  return nullptr;
}

std::size_t AuditReport::count(Severity severity) const {
  std::size_t total = 0;
  for (const Finding& finding : findings) {
    if (finding.severity == severity) {
      ++total;
    }
  }
  return total;
}

std::string AuditReport::summary() const {
  std::size_t critical = 0;
  std::size_t high = 0;
  std::size_t medium = 0;
  for (const Finding& finding : findings) {
    if (finding.severity == Severity::Critical) {
      ++critical;
    } else if (finding.severity == Severity::High) {
      ++high;
    } else if (finding.severity == Severity::Medium) {
      ++medium;
    }
  }
  std::ostringstream stream;
  stream << verdictName(verdict) << ": " << findings.size()
         << " finding(s) [" << critical << " critical, " << high
         << " high, " << medium << " medium]";
  return stream.str();
}

const char* severityName(Severity severity) {
  switch (severity) {
    case Severity::Info:
      return "INFO";
    case Severity::Low:
      return "LOW";
    case Severity::Medium:
      return "MEDIUM";
    case Severity::High:
      return "HIGH";
    case Severity::Critical:
      return "CRITICAL";
  }
  return "UNKNOWN";
}

const char* verdictName(Verdict verdict) {
  switch (verdict) {
    case Verdict::Allow:
      return "ALLOW";
    case Verdict::Warn:
      return "WARN";
    case Verdict::Deny:
      return "DENY";
  }
  return "UNKNOWN";
}

const char* ruleCode(Rule rule) {
  switch (rule) {
    case Rule::None:
      return "GSB_ELF_NONE";
    case Rule::IdentTruncated:
      return "GSB_ELF_IDENT_TRUNCATED";
    case Rule::MagicMismatch:
      return "GSB_ELF_MAGIC_MISMATCH";
    case Rule::NotElf64:
      return "GSB_ELF_NOT_ELF64";
    case Rule::InvalidEncoding:
      return "GSB_ELF_INVALID_ENCODING";
    case Rule::InvalidElfVersion:
      return "GSB_ELF_INVALID_VERSION";
    case Rule::ElfHeaderInvalid:
      return "GSB_ELF_HEADER_INVALID";
    case Rule::ProgramHeaderTableOutOfBounds:
      return "GSB_ELF_PHDR_TABLE_OOB";
    case Rule::ProgramHeaderEntryOutOfBounds:
      return "GSB_ELF_PHDR_ENTRY_OOB";
    case Rule::SectionHeaderTableOutOfBounds:
      return "GSB_ELF_SHDR_TABLE_OOB";
    case Rule::SectionHeaderEntryOutOfBounds:
      return "GSB_ELF_SHDR_ENTRY_OOB";
    case Rule::SectionNameTableOutOfBounds:
      return "GSB_ELF_SHSTRTAB_OOB";
    case Rule::DynamicTableOutOfBounds:
      return "GSB_ELF_DYNAMIC_OOB";
    case Rule::DynamicEntryTruncated:
      return "GSB_ELF_DYNAMIC_ENTRY_TRUNCATED";
    case Rule::DynamicTerminatorMissing:
      return "GSB_ELF_DYNAMIC_NO_NULL";
    case Rule::DynamicPointerOutOfBounds:
      return "GSB_ELF_DYNAMIC_POINTER_OOB";
    case Rule::DynstrOutOfBounds:
      return "GSB_ELF_DYNSTR_OOB";
    case Rule::DynsymOutOfBounds:
      return "GSB_ELF_DYNSYM_OOB";
    case Rule::StringOffsetOutOfBounds:
      return "GSB_ELF_STRING_OFFSET_OOB";
    case Rule::RpathEmptySegment:
      return "GSB_ELF_SEARCHPATH_EMPTY_SEGMENT";
    case Rule::RpathRelativePath:
      return "GSB_ELF_SEARCHPATH_RELATIVE";
    case Rule::RpathWorldWritableDirectory:
      return "GSB_ELF_SEARCHPATH_WORLD_WRITABLE";
    case Rule::RpathParentTraversal:
      return "GSB_ELF_SEARCHPATH_PARENT_TRAVERSAL";
    case Rule::InterpreterUnsafePath:
      return "GSB_ELF_INTERP_UNSAFE";
    case Rule::InterpreterNotAllowed:
      return "GSB_ELF_INTERP_NOT_ALLOWED";
    case Rule::AuditModuleUnauthorized:
      return "GSB_ELF_AUDIT_UNAUTHORIZED";
    case Rule::AuditModuleUnsafePath:
      return "GSB_ELF_AUDIT_UNSAFE";
    case Rule::RelroSegmentMissing:
      return "GSB_ELF_RELRO_MISSING";
    case Rule::BindNowMissing:
      return "GSB_ELF_BIND_NOW_MISSING";
    case Rule::RelroCoverageGap:
      return "GSB_ELF_RELRO_COVERAGE_GAP";
    case Rule::PieNotEnabled:
      return "GSB_ELF_PIE_DISABLED";
    case Rule::VersymTableOutOfBounds:
      return "GSB_ELF_VERSYM_OOB";
    case Rule::VerneedChainCorrupt:
      return "GSB_ELF_VERNEED_CORRUPT";
    case Rule::VersionIndexOutOfRange:
      return "GSB_ELF_VERSION_INDEX_OOR";
    case Rule::KeySymbolUnversioned:
      return "GSB_ELF_KEY_SYMBOL_UNVERSIONED";
    case Rule::FileReadError:
      return "GSB_ELF_FILE_READ_ERROR";
  }
  return "GSB_ELF_UNKNOWN";
}

std::string toJson(const AuditReport& report) {
  std::string json;
  json += "{\n";
  json += "  \"tool\": " + jsonString(kLibraryName) + ",\n";
  json += "  \"version\": " + jsonString(kLibraryVersion) + ",\n";
  json += "  \"parseOk\": " + std::string(report.parseOk ? "true" : "false") +
          ",\n";
  json += "  \"parseError\": " + jsonString(report.parseError) + ",\n";
  json += "  \"verdict\": " + jsonString(verdictName(report.verdict)) + ",\n";

  const ElfInfo& elf = report.elf;
  json += "  \"elf\": {\n";
  json += "    \"elfClass\": " + toDec(elf.elfClass) + ",\n";
  json += "    \"encoding\": " + toDec(elf.encoding) + ",\n";
  json += "    \"type\": " + toDec(elf.type) + ",\n";
  json += "    \"machine\": " + toDec(elf.machine) + ",\n";
  json += "    \"isPie\": " + std::string(elf.isPie ? "true" : "false") +
          ",\n";
  json += "    \"entry\": " + toDec(elf.entry) + ",\n";
  json += "    \"interpreterPresent\": " +
          std::string(elf.interpreterPresent ? "true" : "false") + ",\n";
  json += "    \"interpreter\": " + jsonString(elf.interpreter) + ",\n";
  json += "    \"hasGnuRelro\": " +
          std::string(elf.hasGnuRelro ? "true" : "false") + ",\n";
  json += "    \"hasBindNowTag\": " +
          std::string(elf.hasBindNowTag ? "true" : "false") + ",\n";
  json += "    \"hasFlagsBindNow\": " +
          std::string(elf.hasFlagsBindNow ? "true" : "false") + ",\n";
  json += "    \"hasFlags1Now\": " +
          std::string(elf.hasFlags1Now ? "true" : "false") + ",\n";
  json += "    \"fullRelro\": " +
          std::string(elf.fullRelro ? "true" : "false") + ",\n";
  json += "    \"rpath\": " + jsonStringArray(elf.rpath) + ",\n";
  json += "    \"runpath\": " + jsonStringArray(elf.runpath) + ",\n";
  json += "    \"needed\": " + jsonStringArray(elf.needed) + ",\n";
  json += "    \"soname\": " + jsonString(elf.soname) + ",\n";
  json += "    \"audit\": " + jsonStringArray(elf.audit) + ",\n";
  json += "    \"deaudit\": " + jsonStringArray(elf.deaudit) + ",\n";
  json += "    \"hasVersym\": " +
          std::string(elf.hasVersym ? "true" : "false") + ",\n";
  json += "    \"hasVerneed\": " +
          std::string(elf.hasVerneed ? "true" : "false") + ",\n";

  json += "    \"criticalBindings\": [";
  for (std::size_t i = 0; i < elf.criticalBindings.size(); ++i) {
    const SymbolVersionBinding& binding = elf.criticalBindings[i];
    if (i != 0) {
      json += ",";
    }
    json += "{";
    json += "\"symbol\":" + jsonString(binding.symbol) + ",";
    json += "\"versym\":" + toDec(binding.versym) + ",";
    json += "\"versionIndex\":" + toDec(binding.versionIndex) + ",";
    json += "\"versionName\":" + jsonString(binding.versionName) + ",";
    json += "\"bound\":" + std::string(binding.bound ? "true" : "false");
    json += "}";
  }
  json += "],\n";

  json += "    \"sections\": [";
  for (std::size_t i = 0; i < elf.sections.size(); ++i) {
    const SectionInfo& section = elf.sections[i];
    if (i != 0) {
      json += ",";
    }
    json += "{";
    json += "\"name\":" + jsonString(section.name) + ",";
    json += "\"type\":" + toDec(section.type) + ",";
    json += "\"addr\":" + toDec(section.addr) + ",";
    json += "\"offset\":" + toDec(section.offset) + ",";
    json += "\"size\":" + toDec(section.size);
    json += "}";
  }
  json += "]\n";
  json += "  },\n";

  json += "  \"findings\": [";
  for (std::size_t i = 0; i < report.findings.size(); ++i) {
    const Finding& finding = report.findings[i];
    if (i != 0) {
      json += ",";
    }
    json += "{";
    json += "\"rule\":\"";
    json += ruleCode(finding.rule);
    json += "\",";
    json += "\"severity\":" + jsonString(severityName(finding.severity)) + ",";
    json += "\"blocking\":" +
            std::string(finding.blocking ? "true" : "false") + ",";
    json += "\"target\":" + jsonString(finding.target) + ",";
    json += "\"offset\":" + toDec(finding.offset) + ",";
    json += "\"message\":" + jsonString(finding.message);
    json += "}";
  }
  json += "]\n";
  json += "}\n";
  return json;
}

}  // namespace gsb::elfaudit
