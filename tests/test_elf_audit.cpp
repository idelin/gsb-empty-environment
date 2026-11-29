#include "elfsec/elf_audit.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "elf_builder.h"

using elfsec::AuditOptions;
using elfsec::AuditReport;
using elfsec::FindingCode;
using elfsec::Severity;
using elfsec::audit_elf;
using elfsec_test::BuildConfig;
using elfsec_test::ElfBuilder;
using elfsec_test::Layout;

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool condition, const char* expr, const char* test_name) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  [FAIL] %s: %s\n", test_name, expr);
  }
}

#define EXPECT(cond, name) check(static_cast<bool>(cond), #cond, name)

bool has_code(const AuditReport& r, FindingCode code) {
  return r.find(code) != nullptr;
}

const elfsec::Finding* finding_of(const AuditReport& r, FindingCode code) {
  return r.find(code);
}

// Scans PT_DYNAMIC for a tag and returns the file offset of its d_un value.
uint64_t dyn_value_offset(const std::vector<uint8_t>& image, int64_t tag) {
  for (uint64_t o = Layout::kDynVa; o < Layout::kDynVa + 0x200; o += 16) {
    int64_t cur;
    std::memcpy(&cur, image.data() + o, 8);
    if (cur == tag) return o + 8;
    if (cur == 0) break;
  }
  return 0;
}

void patch_u64(std::vector<uint8_t>& image, uint64_t off, uint64_t val) {
  std::memcpy(image.data() + off, &val, sizeof(val));
}

}  // namespace

// ---------------------------------------------------------------------------
// Happy path.
// ---------------------------------------------------------------------------

static void test_valid_full_relro_pie() {
  const char* name = "valid_full_relro_pie";
  auto image = ElfBuilder(BuildConfig{}).build();
  AuditReport r = audit_elf(image.data(), image.size());
  EXPECT(!r.has_error, name);
  EXPECT(r.full_relro, name);
  EXPECT(!has_code(r, FindingCode::kRelroGapDynamic), name);
  EXPECT(!has_code(r, FindingCode::kRelroGapInitArray), name);
  EXPECT(!has_code(r, FindingCode::kRelroGapFiniArray), name);
  EXPECT(!has_code(r, FindingCode::kRelroGapGot), name);
  EXPECT(!has_code(r, FindingCode::kRelroGapGotPlt), name);
  EXPECT(!has_code(r, FindingCode::kRelrLeaderBitmap), name);
  EXPECT(!has_code(r, FindingCode::kRpathPresent), name);
}

// ---------------------------------------------------------------------------
// RELR attack scenarios.
// ---------------------------------------------------------------------------

static void test_relr_leader_bitmap() {
  const char* name = "relr_leader_bitmap";
  BuildConfig cfg;
  cfg.relr_entries = {uint64_t{1} | (uint64_t{1} << 5)};
  auto image = ElfBuilder(cfg).build();
  AuditReport r = audit_elf(image.data(), image.size());
  EXPECT(r.has_error, name);
  EXPECT(has_code(r, FindingCode::kRelrLeaderBitmap), name);
}

static void test_relr_bitmap_advance_wrap() {
  const char* name = "relr_bitmap_advance_wrap";
  BuildConfig cfg;
  cfg.relr_entries = {0xfffffffffffffe00ULL,
                      uint64_t{1} | (uint64_t{1} << 1)};
  auto image = ElfBuilder(cfg).build();
  AuditReport r = audit_elf(image.data(), image.size());
  EXPECT(r.has_error, name);
  EXPECT(has_code(r, FindingCode::kRelrWrap), name);
}

static void test_relr_address_wrap() {
  const char* name = "relr_address_wrap";
  BuildConfig cfg;
  cfg.relr_entries = {0xfffffffffffffff8ULL};
  auto image = ElfBuilder(cfg).build();
  AuditReport r = audit_elf(image.data(), image.size());
  EXPECT(r.has_error, name);
  EXPECT(has_code(r, FindingCode::kRelrWrap), name);
}

static void test_relr_unaligned_base() {
  const char* name = "relr_unaligned_base";
  BuildConfig cfg;
  cfg.relr_entries = {0x3504};
  auto image = ElfBuilder(cfg).build();
  AuditReport r = audit_elf(image.data(), image.size());
  EXPECT(r.has_error, name);
  EXPECT(has_code(r, FindingCode::kRelrUnalignedBase), name);
}

static void test_relr_target_executable() {
  const char* name = "relr_target_executable";
  BuildConfig cfg;
  cfg.relr_entries = {Layout::kRxBase + 0x10};
  auto image = ElfBuilder(cfg).build();
  AuditReport r = audit_elf(image.data(), image.size());
  EXPECT(r.has_error, name);
  EXPECT(has_code(r, FindingCode::kRelrTargetExecutable), name);
}

static void test_relr_target_nonwritable() {
  const char* name = "relr_target_nonwritable";
  BuildConfig cfg;
  cfg.relr_entries = {0x6100};
  auto image = ElfBuilder(cfg).build();
  AuditReport r = audit_elf(image.data(), image.size());
  EXPECT(r.has_error, name);
  EXPECT(has_code(r, FindingCode::kRelrTargetNonWritable), name);
}

static void test_relr_duplicate_target() {
  const char* name = "relr_duplicate_target";
  BuildConfig cfg;
  cfg.relr_entries = {0x3600, 0x3600};
  auto image = ElfBuilder(cfg).build();
  AuditReport r = audit_elf(image.data(), image.size());
  EXPECT(r.has_error, name);
  EXPECT(has_code(r, FindingCode::kRelrDuplicateTarget), name);
}

static void test_relr_duplicate_via_bitmap() {
  const char* name = "relr_duplicate_via_bitmap";
  BuildConfig cfg;
  // Address entry relocates 0x3600 then advances the cursor to 0x3608. The
  // bitmap sets slot 1, relocating 0x3608. The next address entry repeats
  // 0x3608, which was already relocated by the bitmap.
  cfg.relr_entries = {0x3600,
                      uint64_t{1} | (uint64_t{1} << 1),
                      0x3608};
  auto image = ElfBuilder(cfg).build();
  AuditReport r = audit_elf(image.data(), image.size());
  EXPECT(r.has_error, name);
  EXPECT(has_code(r, FindingCode::kRelrDuplicateTarget), name);
}

static void test_relr_size_misaligned() {
  const char* name = "relr_size_misaligned";
  auto image = ElfBuilder(BuildConfig{}).build();
  uint64_t off = dyn_value_offset(image, 35);
  patch_u64(image, off, 12);
  AuditReport r = audit_elf(image.data(), image.size());
  EXPECT(r.has_error, name);
  EXPECT(has_code(r, FindingCode::kRelrSizeAlignment), name);
}

static void test_relr_bad_entry_size() {
  const char* name = "relr_bad_entry_size";
  auto image = ElfBuilder(BuildConfig{}).build();
  uint64_t off = dyn_value_offset(image, 37);
  patch_u64(image, off, 4);
  AuditReport r = audit_elf(image.data(), image.size());
  EXPECT(r.has_error, name);
  EXPECT(has_code(r, FindingCode::kRelrEntrySize), name);
}

static void test_relr_table_unmapped() {
  const char* name = "relr_table_unmapped";
  auto image = ElfBuilder(BuildConfig{}).build();
  uint64_t off = dyn_value_offset(image, 36);
  patch_u64(image, off, 0x9000);
  AuditReport r = audit_elf(image.data(), image.size());
  EXPECT(r.has_error, name);
  EXPECT(has_code(r, FindingCode::kRelrTableUnmapped), name);
}

// ---------------------------------------------------------------------------
// RPATH / RUNPATH hijack scenarios.
// ---------------------------------------------------------------------------

static AuditReport audit_with_runpath(const std::string& runpath) {
  BuildConfig cfg;
  cfg.runpath = runpath;
  auto image = ElfBuilder(cfg).build();
  return audit_elf(image.data(), image.size());
}

static void test_runpath_origin_accepted() {
  const char* name = "runpath_origin_accepted";
  AuditReport r = audit_with_runpath("$ORIGIN/lib");
  EXPECT(!has_code(r, FindingCode::kPathRelative), name);
  EXPECT(!r.has_error, name);
}

static void test_runpath_braced_origin_accepted() {
  const char* name = "runpath_braced_origin_accepted";
  AuditReport r = audit_with_runpath("${ORIGIN}/lib");
  EXPECT(!has_code(r, FindingCode::kPathRelative), name);
  EXPECT(!r.has_error, name);
}

static void test_runpath_empty_token() {
  const char* name = "runpath_empty_token";
  AuditReport r = audit_with_runpath("/opt/lib::/usr/lib");
  EXPECT(has_code(r, FindingCode::kPathEmpty), name);
  EXPECT(r.has_error, name);
}

static void test_runpath_leading_empty() {
  const char* name = "runpath_leading_empty";
  AuditReport r = audit_with_runpath(":/usr/lib");
  EXPECT(has_code(r, FindingCode::kPathEmpty), name);
}

static void test_runpath_relative() {
  const char* name = "runpath_relative";
  AuditReport r = audit_with_runpath("lib");
  EXPECT(has_code(r, FindingCode::kPathRelative), name);
  EXPECT(r.has_error, name);
}

static void test_runpath_relative_dot() {
  const char* name = "runpath_relative_dot";
  AuditReport r = audit_with_runpath("./lib");
  EXPECT(has_code(r, FindingCode::kPathRelative), name);
  EXPECT(r.has_error, name);
}

static void test_runpath_parent_traversal() {
  const char* name = "runpath_parent_traversal";
  AuditReport r = audit_with_runpath("/opt/app/../sneaky");
  EXPECT(has_code(r, FindingCode::kPathParentTraversal), name);
  EXPECT(r.has_error, name);
}

static void test_runpath_temp_dirs() {
  const char* name = "runpath_temp_dirs";
  EXPECT(audit_with_runpath("/tmp/evil").find(
             FindingCode::kPathTempDirectory) != nullptr,
         name);
  EXPECT(audit_with_runpath("/var/tmp").find(
             FindingCode::kPathTempDirectory) != nullptr,
         name);
  EXPECT(audit_with_runpath("/dev/shm/x").find(
             FindingCode::kPathTempDirectory) != nullptr,
         name);
}

static void test_rpath_present_warning_and_block() {
  const char* name = "rpath_present";
  BuildConfig cfg;
  cfg.include_rpath = true;
  cfg.rpath = "/opt/legacy/lib";
  auto image = ElfBuilder(cfg).build();

  AuditReport warned = audit_elf(image.data(), image.size());
  const elfsec::Finding* f =
      finding_of(warned, FindingCode::kRpathPresent);
  EXPECT(f != nullptr, name);
  EXPECT(f != nullptr && f->severity == Severity::kWarning, name);
  EXPECT(!warned.has_error, name);

  AuditOptions hard;
  hard.disallow_rpath = true;
  AuditReport blocked = audit_elf(image.data(), image.size(), hard);
  const elfsec::Finding* bf =
      finding_of(blocked, FindingCode::kRpathPresent);
  EXPECT(bf != nullptr && bf->severity == Severity::kError, name);
  EXPECT(blocked.has_error, name);
}

static void test_rpath_relative_hijack() {
  const char* name = "rpath_relative_hijack";
  BuildConfig cfg;
  cfg.include_rpath = true;
  cfg.rpath = "../lib";
  auto image = ElfBuilder(cfg).build();
  AuditReport r = audit_elf(image.data(), image.size());
  EXPECT(has_code(r, FindingCode::kPathRelative), name);
  EXPECT(has_code(r, FindingCode::kPathParentTraversal), name);
  EXPECT(r.has_error, name);
}

static void test_runpath_unterminated_string() {
  const char* name = "runpath_unterminated_string";
  auto image = ElfBuilder(BuildConfig{}).build();
  // Point DT_RUNPATH at the last byte of the 0x100-byte string table and
  // overwrite that byte so no NUL remains before the table end.
  uint64_t off = dyn_value_offset(image, 29);
  uint64_t last_index = 0xff;
  patch_u64(image, off, last_index);
  image[Layout::kStrtabVa + last_index] = 'X';
  AuditReport r = audit_elf(image.data(), image.size());
  EXPECT(r.has_error, name);
  EXPECT(has_code(r, FindingCode::kElfStringUnterminated), name);
}

static void test_runpath_index_out_of_bounds() {
  const char* name = "runpath_index_out_of_bounds";
  auto image = ElfBuilder(BuildConfig{}).build();
  uint64_t off = dyn_value_offset(image, 29);
  patch_u64(image, off, 0x500);  // beyond DT_STRSZ (0x100)
  AuditReport r = audit_elf(image.data(), image.size());
  EXPECT(r.has_error, name);
}

// ---------------------------------------------------------------------------
// PT_GNU_RELRO coverage-gap scenarios.
// ---------------------------------------------------------------------------

// Returns the file offset of the RELRO program header (last phdr by default).
uint64_t relro_phdr_offset() {
  ElfBuilder probe;
  probe.build();
  return probe.phdr_entry_offset(probe.phdr_count() - 1);
}

static void test_relro_gap_init_array() {
  const char* name = "relro_gap_init_array";
  auto image = ElfBuilder(BuildConfig{}).build();
  uint64_t ph = relro_phdr_offset();
  // RELRO covers only 0x3000..0x3400, so .init_array (0x3400, 16B) is exposed.
  patch_u64(image, ph + 32, 0x400);  // p_filesz
  patch_u64(image, ph + 40, 0x400);  // p_memsz
  AuditReport r = audit_elf(image.data(), image.size());
  const elfsec::Finding* f =
      finding_of(r, FindingCode::kRelroGapInitArray);
  EXPECT(f != nullptr, name);
  EXPECT(f != nullptr && f->va == Layout::kInitArrayVa, name);
  EXPECT(f != nullptr && f->size == 16, name);
  EXPECT(f != nullptr && f->file_offset == Layout::kInitArrayVa, name);
}

static void test_relro_gap_dynamic() {
  const char* name = "relro_gap_dynamic";
  auto image = ElfBuilder(BuildConfig{}).build();
  uint64_t ph = relro_phdr_offset();
  // RELRO starts after .dynamic begins: prefix of .dynamic stays writable.
  patch_u64(image, ph + 8, 0x3200);   // p_offset
  patch_u64(image, ph + 16, 0x3200);  // p_vaddr
  patch_u64(image, ph + 24, 0x3200);  // p_paddr
  AuditReport r = audit_elf(image.data(), image.size());
  const elfsec::Finding* f =
      finding_of(r, FindingCode::kRelroGapDynamic);
  EXPECT(f != nullptr, name);
  EXPECT(f != nullptr && f->va == Layout::kDynVa, name);
  EXPECT(f != nullptr && f->size == 0x100, name);
}

static void test_relro_gap_got_only_full_relro() {
  const char* name = "relro_gap_got_full_relro";
  auto image = ElfBuilder(BuildConfig{}).build();
  uint64_t ph = relro_phdr_offset();
  // RELRO ends at 0x3430, inside .got (0x3420..0x3440): suffix exposed.
  patch_u64(image, ph + 32, 0x430);
  patch_u64(image, ph + 40, 0x430);
  AuditReport r = audit_elf(image.data(), image.size());
  const elfsec::Finding* got = finding_of(r, FindingCode::kRelroGapGot);
  EXPECT(got != nullptr, name);
  EXPECT(got != nullptr && got->va == 0x3430 && got->size == 0x10, name);
  EXPECT(has_code(r, FindingCode::kRelroGapGotPlt), name);
}

static void test_relro_missing() {
  const char* name = "relro_missing";
  BuildConfig cfg;
  cfg.include_relro = false;
  auto image = ElfBuilder(cfg).build();
  AuditReport r = audit_elf(image.data(), image.size());
  EXPECT(r.has_error, name);
  EXPECT(has_code(r, FindingCode::kRelroMissing), name);
}

static void test_partial_relro_skips_got_check() {
  const char* name = "partial_relro_skips_got";
  BuildConfig cfg;
  cfg.full_relro = false;  // no DF_BIND_NOW -> Partial RELRO
  auto image = ElfBuilder(cfg).build();
  uint64_t ph = relro_phdr_offset();
  // RELRO stops before the GOT, but without BIND_NOW the GOT is not required
  // to be covered. .dynamic / init/fini arrays still must be covered.
  patch_u64(image, ph + 32, 0x180);
  patch_u64(image, ph + 40, 0x180);
  AuditReport r = audit_elf(image.data(), image.size());
  EXPECT(!has_code(r, FindingCode::kRelroGapGot), name);
  EXPECT(!has_code(r, FindingCode::kRelroGapGotPlt), name);
  EXPECT(has_code(r, FindingCode::kRelroGapInitArray), name);
  EXPECT(!r.full_relro, name);
}

// ---------------------------------------------------------------------------
// Structural / malformed-object scenarios.
// ---------------------------------------------------------------------------

static void test_bad_magic() {
  const char* name = "bad_magic";
  auto image = ElfBuilder(BuildConfig{}).build();
  image[0] = 'X';
  AuditReport r = audit_elf(image.data(), image.size());
  EXPECT(r.has_error, name);
  EXPECT(has_code(r, FindingCode::kElfBadMagic), name);
}

static void test_bad_class() {
  const char* name = "bad_class";
  auto image = ElfBuilder(BuildConfig{}).build();
  image[4] = 1;  // ELFCLASS32
  AuditReport r = audit_elf(image.data(), image.size());
  EXPECT(has_code(r, FindingCode::kElfBadClass), name);
}

static void test_bad_data_encoding() {
  const char* name = "bad_data_encoding";
  auto image = ElfBuilder(BuildConfig{}).build();
  image[5] = 2;  // big endian
  AuditReport r = audit_elf(image.data(), image.size());
  EXPECT(has_code(r, FindingCode::kElfBadData), name);
}

static void test_truncated_image() {
  const char* name = "truncated_image";
  auto image = ElfBuilder(BuildConfig{}).build();
  image.resize(8);
  AuditReport r = audit_elf(image.data(), image.size());
  EXPECT(has_code(r, FindingCode::kElfTruncated), name);
}

static void test_phdr_table_out_of_range() {
  const char* name = "phdr_table_out_of_range";
  auto image = ElfBuilder(BuildConfig{}).build();
  uint64_t huge = 0xfffffffffffff000ULL;
  std::memcpy(image.data() + 32, &huge, 8);  // e_phoff
  AuditReport r = audit_elf(image.data(), image.size());
  EXPECT(has_code(r, FindingCode::kElfProgramHeadersOutOfRange), name);
}

static void test_segment_out_of_range() {
  const char* name = "segment_out_of_range";
  auto image = ElfBuilder(BuildConfig{}).build();
  ElfBuilder probe;
  probe.build();
  uint64_t first_load = probe.phdr_entry_offset(0);
  // p_offset + p_filesz must exceed the file length without 64-bit wrap.
  uint64_t huge = image.size() + 0x1000;
  std::memcpy(image.data() + first_load + 8, &huge, 8);   // p_offset
  AuditReport r = audit_elf(image.data(), image.size());
  EXPECT(has_code(r, FindingCode::kElfSegmentOutOfRange), name);
}

static void test_empty_input() {
  const char* name = "empty_input";
  AuditReport r = audit_elf(nullptr, 0);
  EXPECT(r.has_error, name);
  EXPECT(has_code(r, FindingCode::kElfTruncated), name);
}

static void test_missing_dynamic() {
  const char* name = "missing_dynamic";
  auto image = ElfBuilder(BuildConfig{}).build();
  ElfBuilder probe;
  probe.build();
  // Corrupt the PT_DYNAMIC phdr type (index 2) to PT_NULL.
  uint64_t dyn_ph = probe.phdr_entry_offset(2);
  uint32_t zero = 0;
  std::memcpy(image.data() + dyn_ph, &zero, 4);
  AuditReport r = audit_elf(image.data(), image.size());
  EXPECT(has_code(r, FindingCode::kElfDynamicMissing), name);
}

static void test_audit_file_and_missing_path() {
  const char* name = "audit_file";
  auto image = ElfBuilder(BuildConfig{}).build();
  const char* tmpdir = std::getenv("TMPDIR");
  std::string path =
      std::string(tmpdir != nullptr ? tmpdir : "/tmp") + "/elfsec_sample.elf";
  std::FILE* fp = std::fopen(path.c_str(), "wb");
  if (fp == nullptr) {
    check(false, "fopen scratch ELF", name);
    return;
  }
  std::fwrite(image.data(), 1, image.size(), fp);
  std::fclose(fp);

  AuditReport good = elfsec::audit_file(path);
  EXPECT(!good.has_error, name);

  AuditReport missing = elfsec::audit_file(path + ".does_not_exist");
  EXPECT(has_code(missing, FindingCode::kFileOpenFailed), name);
  std::remove(path.c_str());
}

int main() {
  test_valid_full_relro_pie();
  test_relr_leader_bitmap();
  test_relr_bitmap_advance_wrap();
  test_relr_address_wrap();
  test_relr_unaligned_base();
  test_relr_target_executable();
  test_relr_target_nonwritable();
  test_relr_duplicate_target();
  test_relr_duplicate_via_bitmap();
  test_relr_size_misaligned();
  test_relr_bad_entry_size();
  test_relr_table_unmapped();
  test_runpath_origin_accepted();
  test_runpath_braced_origin_accepted();
  test_runpath_empty_token();
  test_runpath_leading_empty();
  test_runpath_relative();
  test_runpath_relative_dot();
  test_runpath_parent_traversal();
  test_runpath_temp_dirs();
  test_rpath_present_warning_and_block();
  test_rpath_relative_hijack();
  test_runpath_unterminated_string();
  test_runpath_index_out_of_bounds();
  test_relro_gap_init_array();
  test_relro_gap_dynamic();
  test_relro_gap_got_only_full_relro();
  test_relro_missing();
  test_partial_relro_skips_got_check();
  test_bad_magic();
  test_bad_class();
  test_bad_data_encoding();
  test_truncated_image();
  test_phdr_table_out_of_range();
  test_segment_out_of_range();
  test_empty_input();
  test_missing_dynamic();
  test_audit_file_and_missing_path();

  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
