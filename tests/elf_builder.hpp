// Test-only deterministic ELF64 fixture builder.
//
// It synthesizes a coherent little-endian ELF64 image in memory with fully
// controlled dynamic section, version tables, interpreter and RELRO layout so
// that every audit policy branch (including corruption) can be exercised
// without a Linux cross-toolchain.

#ifndef GSB_TEST_ELF_BUILDER_HPP
#define GSB_TEST_ELF_BUILDER_HPP

#include <cstdint>
#include <cstring>
#include <algorithm>
#include <map>
#include <string>
#include <vector>

namespace gsb::elfaudit::test {

struct FixtureConfig {
  std::uint16_t eType = 3;  // ET_DYN (PIE) by default
  std::uint16_t machine = 62;  // EM_X86_64

  bool withInterp = true;
  std::string interpPath = "/lib64/ld-linux-x86-64.so.2";

  bool withRelro = true;
  bool relroCoversAll = true;
  bool bindNowTag = true;
  bool flagsBindNow = false;
  bool flags1Now = false;

  std::vector<std::string> rpath;    // one DT_RPATH per element (':' allowed)
  std::vector<std::string> runpath;
  std::vector<std::string> needed = {"libc.so.6"};
  std::string soname;
  std::vector<std::string> audit;
  std::vector<std::string> deaudit;

  bool withVersym = true;
  bool withVerneed = true;
  bool noVersym = false;
  bool noVerneed = false;
  bool truncateVersym = false;  // emit one fewer versym entry than dynsyms
  bool badVerneedChain = false; // vn_next points far outside the image
  std::uint16_t verneedIndex = 2;
  std::string verneedFile = "libc.so.6";
  std::string verneedVersion = "GLIBC_2.34";

  struct SymbolSpec {
    std::string name;
    std::uint16_t versym = 2;  // raw .gnu.version value
  };
  // Critical security imports (each becomes an undefined GLOBAL FUNC sym).
  std::vector<SymbolSpec> criticalSymbols = {
      {"EVP_DigestVerify", 2}, {"getpwnam", 2}, {"pam_authenticate", 2}};
  std::vector<std::string> extraSymbols = {"puts", "malloc"};
};

namespace detail {

class StringTable {
 public:
  std::vector<std::uint8_t> bytes;

  std::uint32_t add(const std::string& value) {
    const auto found = offsets_.find(value);
    if (found != offsets_.end()) {
      return found->second;
    }
    const std::uint32_t offset = static_cast<std::uint32_t>(bytes.size());
    bytes.insert(bytes.end(), value.begin(), value.end());
    bytes.push_back(0);
    offsets_[value] = offset;
    return offset;
  }

 private:
  std::map<std::string, std::uint32_t> offsets_;
};

inline void putU16(std::vector<std::uint8_t>& image, std::uint64_t offset,
                   std::uint16_t value) {
  image[static_cast<std::size_t>(offset)] =
      static_cast<std::uint8_t>(value & 0xffU);
  image[static_cast<std::size_t>(offset + 1)] =
      static_cast<std::uint8_t>((value >> 8) & 0xffU);
}

inline void putU32(std::vector<std::uint8_t>& image, std::uint64_t offset,
                   std::uint32_t value) {
  for (int i = 0; i < 4; ++i) {
    image[static_cast<std::size_t>(offset + static_cast<std::uint64_t>(i))] =
        static_cast<std::uint8_t>((value >> (8 * i)) & 0xffU);
  }
}

inline void putU64(std::vector<std::uint8_t>& image, std::uint64_t offset,
                   std::uint64_t value) {
  for (int i = 0; i < 8; ++i) {
    image[static_cast<std::size_t>(offset + static_cast<std::uint64_t>(i))] =
        static_cast<std::uint8_t>((value >> (8 * i)) & 0xffU);
  }
}

inline void writeBytesAt(std::vector<std::uint8_t>& image,
                         std::uint64_t offset,
                         const std::vector<std::uint8_t>& bytes) {
  std::memcpy(image.data() + static_cast<std::size_t>(offset), bytes.data(),
              bytes.size());
}

inline std::vector<std::uint8_t> toBytes(const std::string& value) {
  std::vector<std::uint8_t> bytes(value.begin(), value.end());
  bytes.push_back(0);
  return bytes;
}

inline std::uint64_t countDynamicEntries(const FixtureConfig& cfg) {
  std::uint64_t count = 1;  // DT_NULL
  count += cfg.needed.size();
  if (!cfg.soname.empty()) {
    count += 1;
  }
  count += cfg.rpath.size();
  count += cfg.runpath.size();
  count += cfg.audit.size();
  count += cfg.deaudit.size();
  count += 3;  // DT_STRTAB, DT_SYMTAB, DT_STRSZ
  count += 1;  // DT_SYMENT
  if (cfg.withVersym && !cfg.noVersym) {
    count += 1;  // DT_VERSYM
  }
  if (cfg.withVerneed && !cfg.noVerneed) {
    count += 2;  // DT_VERNEED, DT_VERNEEDNUM
  }
  count += 2;  // DT_INIT_ARRAY, DT_INIT_ARRAYSZ
  if (cfg.bindNowTag) {
    count += 1;
  }
  if (cfg.flagsBindNow) {
    count += 1;
  }
  if (cfg.flags1Now) {
    count += 1;
  }
  return count;
}

}  // namespace detail

// Build a complete ELF64 fixture image. All virtual addresses are identity
// mapped (vaddr == file offset) via a single PT_LOAD covering the image.
inline std::vector<std::uint8_t> buildElf64Fixture(const FixtureConfig& cfg) {
  using namespace detail;

  StringTable dynstr;
  dynstr.add("");  // offset 0 reserved
  const std::uint32_t verneedFileOffset = dynstr.add(cfg.verneedFile);
  const std::uint32_t verneedVersionOffset = dynstr.add(cfg.verneedVersion);
  for (const std::string& needed : cfg.needed) {
    dynstr.add(needed);
  }
  if (!cfg.soname.empty()) {
    dynstr.add(cfg.soname);
  }
  for (const std::string& value : cfg.rpath) {
    dynstr.add(value);
  }
  for (const std::string& value : cfg.runpath) {
    dynstr.add(value);
  }
  for (const std::string& value : cfg.audit) {
    dynstr.add(value);
  }
  for (const std::string& value : cfg.deaudit) {
    dynstr.add(value);
  }
  for (const FixtureConfig::SymbolSpec& symbol : cfg.criticalSymbols) {
    dynstr.add(symbol.name);
  }
  for (const std::string& name : cfg.extraSymbols) {
    dynstr.add(name);
  }

  const std::vector<std::uint8_t> interpBytes =
      cfg.withInterp ? toBytes(cfg.interpPath) : std::vector<std::uint8_t>{};

  // Section-name string table.
  StringTable shstr;
  shstr.add("");
  const std::uint32_t nameInterp = shstr.add(".interp");
  const std::uint32_t nameDynstr = shstr.add(".dynstr");
  const std::uint32_t nameDynsym = shstr.add(".dynsym");
  const std::uint32_t nameVersym = shstr.add(".gnu.version");
  const std::uint32_t nameVerneed = shstr.add(".gnu.version_r");
  const std::uint32_t nameDynamic = shstr.add(".dynamic");
  const std::uint32_t nameGot = shstr.add(".got");
  const std::uint32_t nameGotPlt = shstr.add(".got.plt");
  const std::uint32_t nameInitArray = shstr.add(".init_array");
  const std::uint32_t nameShstrtab = shstr.add(".shstrtab");

  const bool emitVersym = cfg.withVersym && !cfg.noVersym;
  const bool emitVerneed = cfg.withVerneed && !cfg.noVerneed;

  const std::uint64_t dynsymCount =
      1 + static_cast<std::uint64_t>(cfg.criticalSymbols.size()) +
      static_cast<std::uint64_t>(cfg.extraSymbols.size());
  std::uint64_t versymEntries = dynsymCount;
  if (cfg.truncateVersym) {
    versymEntries = dynsymCount > 0 ? dynsymCount - 1 : 0;
  }

  const std::uint64_t dynamicEntryCount = countDynamicEntries(cfg);
  const std::uint64_t dynamicBytes = dynamicEntryCount * 16;

  // ---- Layout pass: fixed Ehdr (64) + Phdr table at offset 64 ----
  const std::uint32_t phNum =
      2 + (cfg.withInterp ? 1U : 0U) + (cfg.withRelro ? 1U : 0U);
  std::uint64_t cursor = 64 + static_cast<std::uint64_t>(phNum) * 56;
  auto alignTo = [&cursor](std::uint64_t alignment) {
    cursor = (cursor + alignment - 1) & ~(alignment - 1);
  };

  std::uint64_t offInterp = 0;
  if (cfg.withInterp) {
    alignTo(1);
    offInterp = cursor;
    cursor += interpBytes.size();
  }

  alignTo(1);
  const std::uint64_t offDynstr = cursor;
  cursor += dynstr.bytes.size();

  alignTo(8);
  const std::uint64_t offDynsym = cursor;
  cursor += dynsymCount * 24;

  std::uint64_t offVersym = 0;
  std::uint64_t versymBytes = 0;
  if (emitVersym) {
    alignTo(2);
    offVersym = cursor;
    versymBytes = versymEntries * 2;
    cursor += versymBytes;
  }

  std::uint64_t offVerneed = 0;
  if (emitVerneed) {
    alignTo(8);
    offVerneed = cursor;
    cursor += 32;  // one Verneed + one Vernaux
  }

  alignTo(8);
  const std::uint64_t offDynamic = cursor;
  cursor += dynamicBytes;

  alignTo(8);
  const std::uint64_t offGot = cursor;
  cursor += 24;

  alignTo(8);
  const std::uint64_t offGotPlt = cursor;
  cursor += 24;

  alignTo(8);
  const std::uint64_t offInitArray = cursor;
  cursor += 8;

  alignTo(1);
  const std::uint64_t offShstr = cursor;
  cursor += shstr.bytes.size();

  const std::uint32_t shNum =
      1 + 7U + (cfg.withInterp ? 1U : 0U) + (emitVersym ? 1U : 0U) +
      (emitVerneed ? 1U : 0U);
  alignTo(8);
  const std::uint64_t offShdr = cursor;
  cursor += static_cast<std::uint64_t>(shNum) * 64;
  const std::uint64_t totalSize = cursor;

  // RELRO coverage window.
  std::uint64_t relroStart = offGot;
  std::uint64_t relroEnd = offGot + 24;
  relroStart = std::min(relroStart, offGotPlt);
  relroEnd = std::max(relroEnd, offGotPlt + 24);
  relroStart = std::min(relroStart, offDynamic);
  relroEnd = std::max(relroEnd, offDynamic + dynamicBytes);
  relroStart = std::min(relroStart, offInitArray);
  relroEnd = std::max(relroEnd, offInitArray + 8);
  if (!cfg.relroCoversAll) {
    relroStart = offDynamic;
    relroEnd = offDynamic + dynamicBytes;
  }

  std::vector<std::uint8_t> image(static_cast<std::size_t>(totalSize), 0);

  // ---- ELF header ----
  image[0] = 0x7f;
  image[1] = static_cast<std::uint8_t>('E');
  image[2] = static_cast<std::uint8_t>('L');
  image[3] = static_cast<std::uint8_t>('F');
  image[4] = 2;  // ELFCLASS64
  image[5] = 1;  // ELFDATA2LSB
  image[6] = 1;  // EV_CURRENT
  image[7] = 0;  // ELFOSABI_NONE
  putU16(image, 16, cfg.eType);
  putU16(image, 18, cfg.machine);
  putU32(image, 20, 1);  // e_version
  putU64(image, 24, 0);  // e_entry
  putU64(image, 32, 64);  // e_phoff
  putU64(image, 40, offShdr);  // e_shoff
  putU32(image, 48, 0);  // e_flags
  putU16(image, 52, 64);  // e_ehsize
  putU16(image, 54, 56);  // e_phentsize
  putU16(image, 56, static_cast<std::uint16_t>(phNum));
  putU16(image, 58, 64);  // e_shentsize
  putU16(image, 60, static_cast<std::uint16_t>(shNum));
  putU16(image, 62, static_cast<std::uint16_t>(shNum - 1));  // .shstrtab

  // ---- Program headers ----
  std::uint64_t ph = 64;
  auto writePhdr = [&](std::uint32_t type, std::uint32_t flags,
                      std::uint64_t offset, std::uint64_t vaddr,
                      std::uint64_t filesz, std::uint64_t align) {
    putU32(image, ph + 0, type);
    putU32(image, ph + 4, flags);
    putU64(image, ph + 8, offset);
    putU64(image, ph + 16, vaddr);
    putU64(image, ph + 24, vaddr);  // p_paddr
    putU64(image, ph + 32, filesz);
    putU64(image, ph + 40, filesz);  // p_memsz
    putU64(image, ph + 48, align);
    ph += 56;
  };
  writePhdr(1 /* PT_LOAD */, 5 /* R+X */, 0, 0, totalSize, 0x1000);
  writePhdr(2 /* PT_DYNAMIC */, 6 /* R+W */, offDynamic, offDynamic,
            dynamicBytes, 8);
  if (cfg.withInterp) {
    writePhdr(3 /* PT_INTERP */, 4 /* R */, offInterp, offInterp,
              interpBytes.size(), 1);
  }
  if (cfg.withRelro) {
    writePhdr(0x6474e552U /* PT_GNU_RELRO */, 4 /* R */, relroStart,
              relroStart, relroEnd - relroStart, 1);
  }

  // ---- Content blocks ----
  if (cfg.withInterp) {
    writeBytesAt(image, offInterp, interpBytes);
  }
  writeBytesAt(image, offDynstr, dynstr.bytes);
  writeBytesAt(image, offShstr, shstr.bytes);

  // .dynsym: null symbol first, then critical imports, then extra symbols.
  std::uint64_t symCursor = offDynsym + 24;  // skip null Sym
  auto writeUndefinedSym = [&](const std::string& name) {
    const std::uint32_t nameOffset = dynstr.add(name);
    putU32(image, symCursor + 0, nameOffset);
    image[static_cast<std::size_t>(symCursor + 4)] = 0x12;  // GLOBAL FUNC
    image[static_cast<std::size_t>(symCursor + 5)] = 0;     // st_other
    putU16(image, symCursor + 6, 0);  // st_shndx == SHN_UNDEF
    putU64(image, symCursor + 8, 0);   // st_value
    putU64(image, symCursor + 16, 0);  // st_size
    symCursor += 24;
  };
  for (const FixtureConfig::SymbolSpec& symbol : cfg.criticalSymbols) {
    writeUndefinedSym(symbol.name);
  }
  for (const std::string& name : cfg.extraSymbols) {
    writeUndefinedSym(name);
  }

  // .gnu.version: one Elf64_Half per dynsym.
  if (emitVersym) {
    std::vector<std::uint16_t> versym(dynsymCount, 2);
    versym[0] = 0;  // VER_NDX_LOCAL for the null symbol
    for (std::size_t i = 0; i < cfg.criticalSymbols.size(); ++i) {
      versym[1 + i] = cfg.criticalSymbols[i].versym;
    }
    for (std::uint64_t i = 0; i < versymEntries; ++i) {
      putU16(image, offVersym + i * 2,
             i < versym.size() ? versym[static_cast<std::size_t>(i)] : 0);
    }
  }

  // .gnu.version_r: one Verneed + one Vernaux.
  if (emitVerneed) {
    putU16(image, offVerneed + 0, 1);    // vn_version
    putU16(image, offVerneed + 2, 1);    // vn_cnt
    putU32(image, offVerneed + 4, verneedFileOffset);
    putU32(image, offVerneed + 8, 16);  // vn_aux (relative to Verneed)
    putU32(image, offVerneed + 12,
           cfg.badVerneedChain ? 0x2000U : 0U);  // vn_next
    const std::uint64_t aux = offVerneed + 16;
    putU32(image, aux + 0, 0x01234567U);  // vna_hash
    putU16(image, aux + 4, 0);            // vna_flags
    putU16(image, aux + 6, cfg.verneedIndex);  // vna_other
    putU32(image, aux + 8, verneedVersionOffset);
    putU32(image, aux + 12, 0);            // vna_next
  }

  // .dynamic entries (d_val for string tags is a .dynstr offset; pointer
  // tags use identity-mapped file offsets == virtual addresses).
  struct DynReq {
    std::int64_t tag;
    std::uint64_t value;
  };
  std::vector<DynReq> dynamic;
  for (const std::string& needed : cfg.needed) {
    dynamic.push_back({1, dynstr.add(needed)});
  }
  if (!cfg.soname.empty()) {
    dynamic.push_back({14 /* DT_SONAME */, dynstr.add(cfg.soname)});
  }
  for (const std::string& value : cfg.rpath) {
    dynamic.push_back({15 /* DT_RPATH */, dynstr.add(value)});
  }
  for (const std::string& value : cfg.runpath) {
    dynamic.push_back({29 /* DT_RUNPATH */, dynstr.add(value)});
  }
  for (const std::string& value : cfg.audit) {
    dynamic.push_back({0x6ffffefcLL /* DT_AUDIT */, dynstr.add(value)});
  }
  for (const std::string& value : cfg.deaudit) {
    dynamic.push_back({0x6ffffefbLL /* DT_DEPAUDIT */, dynstr.add(value)});
  }
  dynamic.push_back({5 /* DT_STRTAB */, offDynstr});
  dynamic.push_back({6 /* DT_SYMTAB */, offDynsym});
  dynamic.push_back({10 /* DT_STRSZ */, static_cast<std::uint64_t>(dynstr.bytes.size())});
  dynamic.push_back({11 /* DT_SYMENT */, 24});
  if (emitVersym) {
    dynamic.push_back({0x6ffffff0LL /* DT_VERSYM */, offVersym});
  }
  if (emitVerneed) {
    dynamic.push_back({0x6ffffffeLL /* DT_VERNEED */, offVerneed});
    dynamic.push_back({0x6fffffffLL /* DT_VERNEEDNUM */, 1});
  }
  dynamic.push_back({25 /* DT_INIT_ARRAY */, offInitArray});
  dynamic.push_back({27 /* DT_INIT_ARRAYSZ */, 8});
  if (cfg.bindNowTag) {
    dynamic.push_back({24 /* DT_BIND_NOW */, 0});
  }
  if (cfg.flagsBindNow) {
    dynamic.push_back({30 /* DT_FLAGS */, 0x8ULL /* DF_BIND_NOW */});
  }
  if (cfg.flags1Now) {
    dynamic.push_back({0x6ffffffbLL /* DT_FLAGS_1 */, 0x1ULL /* DF_1_NOW */});
  }
  dynamic.push_back({0 /* DT_NULL */, 0});

  if (dynamic.size() != dynamicEntryCount) {
    // Layout count must match the emitted table; this is a builder bug.
    return {};
  }
  for (std::size_t i = 0; i < dynamic.size(); ++i) {
    const std::uint64_t entry = offDynamic + static_cast<std::uint64_t>(i) * 16;
    putU64(image, entry + 0, static_cast<std::uint64_t>(dynamic[i].tag));
    putU64(image, entry + 8, dynamic[i].value);
  }

  // .got / .got.plt / .init_array payloads (zeros are valid placeholders).
  // (already zero-initialized)

  // ---- Section headers ----
  std::uint64_t sh = offShdr;
  auto writeShdr = [&](std::uint32_t nameOffset, std::uint32_t type,
                       std::uint64_t flags, std::uint64_t addr,
                       std::uint64_t offset, std::uint64_t size,
                       std::uint32_t link, std::uint64_t entsize) {
    putU32(image, sh + 0, nameOffset);
    putU32(image, sh + 4, type);
    putU64(image, sh + 8, flags);
    putU64(image, sh + 16, addr);
    putU64(image, sh + 24, offset);
    putU64(image, sh + 32, size);
    putU32(image, sh + 40, link);
    putU32(image, sh + 44, 0);  // sh_info
    putU64(image, sh + 48, 8);  // sh_addralign
    putU64(image, sh + 56, entsize);
    sh += 64;
  };
  // Section indices (0 is NULL). Only the link-target indices are retained;
  // the remaining positions are consumed in write order below.
  std::uint32_t nextIndex = 1;
  if (cfg.withInterp) {
    ++nextIndex;  // .interp
  }
  const std::uint32_t dynstrIndex = nextIndex++;
  const std::uint32_t dynsymIndex = nextIndex++;
  if (emitVersym) {
    ++nextIndex;  // .gnu.version
  }
  if (emitVerneed) {
    ++nextIndex;  // .gnu.version_r
  }
  ++nextIndex;  // .dynamic
  ++nextIndex;  // .got
  ++nextIndex;  // .got.plt
  ++nextIndex;  // .init_array
  ++nextIndex;  // .shstrtab

  // shdr[0] = NULL
  sh += 64;
  if (cfg.withInterp) {
    writeShdr(nameInterp, 1 /* SHT_PROGBITS */, 2 /* SHF_ALLOC */,
              offInterp, offInterp, interpBytes.size(), 0, 0);
  }
  writeShdr(nameDynstr, 3 /* SHT_STRTAB */, 2, offDynstr, offDynstr,
            dynstr.bytes.size(), 0, 0);
  writeShdr(nameDynsym, 11 /* SHT_DYNSYM */, 2, offDynsym, offDynsym,
            dynsymCount * 24, dynstrIndex, 24);
  if (emitVersym) {
    writeShdr(nameVersym, 0x6fffffffU /* SHT_GNU_versym */, 2, offVersym,
              offVersym, versymBytes, dynsymIndex, 2);
  }
  if (emitVerneed) {
    writeShdr(nameVerneed, 0x6ffffffeU /* SHT_GNU_verneed */, 2, offVerneed,
              offVerneed, 32, dynstrIndex, 0);
  }
  writeShdr(nameDynamic, 6 /* SHT_DYNAMIC */, 3 /* ALLOC+WRITE */,
            offDynamic, offDynamic, dynamicBytes, dynstrIndex, 16);
  writeShdr(nameGot, 1, 3, offGot, offGot, 24, 0, 0);
  writeShdr(nameGotPlt, 1, 3, offGotPlt, offGotPlt, 24, 0, 0);
  writeShdr(nameInitArray, 1, 3, offInitArray, offInitArray, 8, 0, 8);
  writeShdr(nameShstrtab, 3, 0, 0, offShstr, shstr.bytes.size(), 0, 0);

  return image;
}

}  // namespace gsb::elfaudit::test

#endif  // GSB_TEST_ELF_BUILDER_HPP
