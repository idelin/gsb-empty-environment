// Test-only synthetic ELF64 little-endian image builder. It constructs a
// well-formed PIE-like object with PT_LOAD (R+X), PT_LOAD (RW), PT_DYNAMIC
// and PT_GNU_RELRO, a full section table and configurable DT_RELR / search
// paths. No part of this file is linked into the shipped library.

#ifndef ELFSEC_TESTS_ELF_BUILDER_H
#define ELFSEC_TESTS_ELF_BUILDER_H

#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace elfsec_test {

struct Layout {
  static constexpr uint64_t kPage = 0x1000;
  static constexpr uint64_t kRwBase = 0x3000;
  static constexpr uint64_t kRwEnd = 0x4000;
  static constexpr uint64_t kRxBase = 0x4000;
  static constexpr uint64_t kRxEnd = 0x6000;
  static constexpr uint64_t kFileSize = 0x7000;

  static constexpr uint64_t kStrtabVa = 0x3000;
  static constexpr uint64_t kDynVa = 0x3100;
  static constexpr uint64_t kRelrVa = 0x3300;
  static constexpr uint64_t kInitArrayVa = 0x3400;
  static constexpr uint64_t kFiniArrayVa = 0x3410;
  static constexpr uint64_t kGotVa = 0x3420;
  static constexpr uint64_t kGotPltVa = 0x3440;

  static constexpr uint64_t kShstrtabOff = 0x6000;
  static constexpr uint64_t kShdrOff = 0x6100;
};

struct BuildConfig {
  bool include_relro = true;
  bool full_relro = true;
  bool include_relr = true;
  bool include_rpath = false;
  std::string runpath = "$ORIGIN/lib";
  std::string rpath = "";
  std::vector<uint64_t> relr_entries = {
      0x3500,
      uint64_t{1} | (uint64_t{1} << 1) | (uint64_t{1} << 3),
      0x3700,
      uint64_t{1} | (uint64_t{1} << 62),
  };
};

class ElfBuilder {
 public:
  explicit ElfBuilder(BuildConfig config = {}) : cfg_(std::move(config)) {
    image_.assign(Layout::kFileSize, 0);
  }

  std::vector<uint8_t> build() {
    build_strings();
    build_dynamic();
    build_relr();
    build_program_headers();
    build_sections();
    build_ehdr();
    return image_;
  }

  void patch_u16(uint64_t off, uint16_t v) { put16(off, v); }
  void patch_u32(uint64_t off, uint32_t v) { put32(off, v); }
  void patch_u64(uint64_t off, uint64_t v) { put64(off, v); }
  uint8_t* at(uint64_t off) { return image_.data() + off; }

  uint32_t phdr_count() const { return phdr_count_; }
  uint64_t phdr_entry_offset(uint32_t idx) const {
    return 64 + static_cast<uint64_t>(idx) * 56u;
  }

 private:
  BuildConfig cfg_;
  std::vector<uint8_t> image_;
  uint32_t phdr_count_ = 0;

  uint32_t shstr_shstrtab_ = 1;
  uint32_t shstr_dynstr_ = 0;
  uint32_t shstr_dynamic_ = 0;
  uint32_t shstr_relr_ = 0;
  uint32_t shstr_init_ = 0;
  uint32_t shstr_fini_ = 0;
  uint32_t shstr_got_ = 0;
  uint32_t shstr_gotplt_ = 0;
  uint32_t shstr_text_ = 0;

  uint32_t dynstr_runpath_ = 0;
  uint32_t dynstr_rpath_ = 0;

  void put16(uint64_t off, uint16_t v) {
    std::memcpy(image_.data() + off, &v, sizeof(v));
  }
  void put32(uint64_t off, uint32_t v) {
    std::memcpy(image_.data() + off, &v, sizeof(v));
  }
  void put64(uint64_t off, uint64_t v) {
    std::memcpy(image_.data() + off, &v, sizeof(v));
  }

  void put_cstr(uint64_t off, const std::string& s) {
    std::memcpy(image_.data() + off, s.data(), s.size());
    image_[static_cast<std::size_t>(off + s.size())] = '\0';
  }

  uint32_t append_shstr(uint64_t base, uint32_t* cursor,
                        const std::string& s) {
    uint32_t start = *cursor;
    put_cstr(base + start, s);
    *cursor = start + static_cast<uint32_t>(s.size()) + 1u;
    return start;
  }

  void build_strings() {
    // Dynamic string table at 0x3000: NUL, then runpath, then rpath.
    uint32_t cursor = 0;
    image_[Layout::kStrtabVa] = '\0';
    cursor = 1;
    dynstr_runpath_ = cursor;
    put_cstr(Layout::kStrtabVa + cursor, cfg_.runpath);
    cursor += static_cast<uint32_t>(cfg_.runpath.size()) + 1u;
    dynstr_rpath_ = cursor;
    put_cstr(Layout::kStrtabVa + cursor,
             cfg_.rpath.empty() ? std::string("rpath") : cfg_.rpath);

    // Section-header string table at 0x6000.
    uint32_t sh_cursor = 0;
    image_[Layout::kShstrtabOff] = '\0';
    sh_cursor = 1;
    shstr_shstrtab_ =
        append_shstr(Layout::kShstrtabOff, &sh_cursor, ".shstrtab");
    shstr_dynstr_ =
        append_shstr(Layout::kShstrtabOff, &sh_cursor, ".dynstr");
    shstr_dynamic_ =
        append_shstr(Layout::kShstrtabOff, &sh_cursor, ".dynamic");
    shstr_relr_ =
        append_shstr(Layout::kShstrtabOff, &sh_cursor, ".relr.dyn");
    shstr_init_ =
        append_shstr(Layout::kShstrtabOff, &sh_cursor, ".init_array");
    shstr_fini_ =
        append_shstr(Layout::kShstrtabOff, &sh_cursor, ".fini_array");
    shstr_got_ =
        append_shstr(Layout::kShstrtabOff, &sh_cursor, ".got");
    shstr_gotplt_ =
        append_shstr(Layout::kShstrtabOff, &sh_cursor, ".got.plt");
    shstr_text_ =
        append_shstr(Layout::kShstrtabOff, &sh_cursor, ".text");
  }

  void dyn_entry(uint64_t off, int64_t tag, uint64_t val) {
    put64(off, static_cast<uint64_t>(tag));
    put64(off + 8, val);
  }

  void build_dynamic() {
    uint64_t off = Layout::kDynVa;
    auto add = [&](int64_t tag, uint64_t val) {
      dyn_entry(off, tag, val);
      off += 16;
    };
    add(5, Layout::kStrtabVa);                // DT_STRTAB
    add(10, 0x100);                           // DT_STRSZ
    add(3, Layout::kGotPltVa);                // DT_PLTGOT
    add(25, Layout::kInitArrayVa);            // DT_INIT_ARRAY
    add(27, 16);                              // DT_INIT_ARRAYSZ
    add(26, Layout::kFiniArrayVa);            // DT_FINI_ARRAY
    add(28, 8);                               // DT_FINI_ARRAYSZ
    if (cfg_.full_relro) add(30, 0x8);        // DT_FLAGS: DF_BIND_NOW
    add(29, dynstr_runpath_);                 // DT_RUNPATH
    if (cfg_.include_rpath) add(15, dynstr_rpath_);
    if (cfg_.include_relr) {
      add(36, Layout::kRelrVa);               // DT_RELR
      add(35, cfg_.relr_entries.size() * 8u);  // DT_RELRSZ
      add(37, 8);                             // DT_RELRENT
    }
    add(0, 0);                                // DT_NULL
  }

  void build_relr() {
    if (!cfg_.include_relr) return;
    for (std::size_t i = 0; i < cfg_.relr_entries.size(); ++i) {
      put64(Layout::kRelrVa + i * 8u, cfg_.relr_entries[i]);
    }
  }

  void phdr(uint32_t idx, uint32_t type, uint32_t flags, uint64_t offset,
            uint64_t vaddr, uint64_t filesz, uint64_t memsz,
            uint64_t align) {
    uint64_t off = 64 + static_cast<uint64_t>(idx) * 56u;
    put32(off + 0, type);
    put32(off + 4, flags);
    put64(off + 8, offset);
    put64(off + 16, vaddr);
    put64(off + 24, vaddr);
    put64(off + 32, filesz);
    put64(off + 40, memsz);
    put64(off + 48, align);
  }

  void build_program_headers() {
    uint32_t n = 0;
    phdr(n++, 1, 6, Layout::kRwBase, Layout::kRwBase,
         Layout::kRwEnd - Layout::kRwBase,
         Layout::kRwEnd - Layout::kRwBase, Layout::kPage);  // RW
    phdr(n++, 1, 5, Layout::kRxBase, Layout::kRxBase,
         Layout::kRxEnd - Layout::kRxBase,
         Layout::kRxEnd - Layout::kRxBase, Layout::kPage);  // R+X
    phdr(n++, 2, 6, Layout::kDynVa, Layout::kDynVa, 0x200, 0x200, 8);
    if (cfg_.include_relro) {
      phdr(n++, 0x6474e552, 4, Layout::kRwBase, Layout::kRwBase,
           Layout::kRwEnd - Layout::kRwBase,
           Layout::kRwEnd - Layout::kRwBase, 1);
    }
    phdr_count_ = n;
  }

  void shdr(uint32_t idx, uint32_t name, uint32_t type, uint64_t flags,
            uint64_t addr, uint64_t offset, uint64_t size,
            uint32_t link = 0, uint64_t addralign = 1,
            uint64_t entsize = 0) {
    uint64_t off = Layout::kShdrOff + static_cast<uint64_t>(idx) * 64u;
    put32(off + 0, name);
    put32(off + 4, type);
    put64(off + 8, flags);
    put64(off + 16, addr);
    put64(off + 24, offset);
    put64(off + 32, size);
    put32(off + 40, link);
    put32(off + 44, 0);
    put64(off + 48, addralign);
    put64(off + 56, entsize);
  }

  void build_sections() {
    uint32_t i = 0;
    shdr(i++, 0, 0, 0, 0, 0, 0);                                  // NULL
    shdr(i++, shstr_dynstr_, 3, 0, 0, Layout::kStrtabVa, 0x100, 0,
         1, 0);                                                   // .dynstr
    shdr(i++, shstr_dynamic_, 6, 3, Layout::kDynVa, Layout::kDynVa,
         0x200, 1, 8, 16);                                        // .dynamic
    if (cfg_.include_relr) {
      shdr(i++, shstr_relr_, 0x6fffff8, 2, Layout::kRelrVa,
           Layout::kRelrVa, cfg_.relr_entries.size() * 8u, 0, 8, 8);
    }
    shdr(i++, shstr_init_, 14, 3, Layout::kInitArrayVa,
         Layout::kInitArrayVa, 16, 0, 8, 8);   // .init_array
    shdr(i++, shstr_fini_, 15, 3, Layout::kFiniArrayVa,
         Layout::kFiniArrayVa, 8, 0, 8, 8);    // .fini_array
    shdr(i++, shstr_got_, 1, 3, Layout::kGotVa, Layout::kGotVa, 0x20, 0,
         8, 8);                                // .got
    shdr(i++, shstr_gotplt_, 1, 3, Layout::kGotPltVa,
         Layout::kGotPltVa, 0x30, 0, 8, 8);    // .got.plt
    shdr(i++, shstr_text_, 1, 6, 0, Layout::kRxBase,
         Layout::kRxBase, 0x200, 0, 16);       // .text
    shdr(i++, shstr_shstrtab_, 3, 0, 0, Layout::kShstrtabOff,
         0x100, 0, 1, 0);                      // .shstrtab
    shnum_ = i;
  }

  uint32_t shnum_ = 0;

  void build_ehdr() {
    image_[0] = 0x7f;
    image_[1] = 'E';
    image_[2] = 'L';
    image_[3] = 'F';
    image_[4] = 2;   // ELFCLASS64
    image_[5] = 1;   // ELFDATA2LSB
    image_[6] = 1;   // EV_CURRENT
    image_[7] = 0;   // SYSV ABI
    // e_type(16)=ET_DYN(3), e_machine(18)=EM_X86_64(62), e_version(20)=1
    put16(16, 3);
    put16(18, 62);
    put32(20, 1);
    put64(24, 0);                   // e_entry
    put64(32, 64);                  // e_phoff
    put64(40, Layout::kShdrOff);    // e_shoff
    put32(48, 0);                   // e_flags
    put16(52, 64);                  // e_ehsize
    put16(54, 56);                  // e_phentsize
    put16(56, static_cast<uint16_t>(phdr_count_));  // e_phnum
    put16(58, 64);                  // e_shentsize
    put16(60, static_cast<uint16_t>(shnum_));       // e_shnum
    put16(62, static_cast<uint16_t>(shnum_ - 1u));  // e_shstrndx
  }
};

}  // namespace elfsec_test

#endif  // ELFSEC_TESTS_ELF_BUILDER_H
