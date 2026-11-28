#include "macho_audit/macho_audit.h"
#include "test_image_builder.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace ma = macho_audit;
namespace mat = macho_audit_test;

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool condition, const char* expr, const char* file, int line) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL %s:%d: %s\n", file, line, expr);
  }
}

#define CHECK(cond) check((cond), #cond, __FILE__, __LINE__)

bool has_code(const ma::Report& report, const std::string& code) {
  return report.has_code(code);
}

bool has_severity(const ma::Report& report, ma::Severity severity) {
  for (const ma::Finding& finding : report.findings) {
    if (finding.severity == severity) {
      return true;
    }
  }
  return false;
}

void run(const char* name, void (*fn)()) {
  const int before = g_failures;
  std::printf("[ RUN  ] %s\n", name);
  fn();
  if (g_failures == before) {
    std::printf("[ PASS ] %s\n", name);
  } else {
    std::printf("[ FAIL ] %s\n", name);
  }
}

} // namespace

// ---- Valid images ----------------------------------------------------------

static void test_valid_arm64() {
  mat::ImageConfig cfg;
  cfg.cpu_type = mat::ImageBuilder::CPU_ARM64;
  mat::ImageBuilder builder(cfg);
  const ma::Report report = ma::audit(builder.bytes());

  CHECK(report.ok());
  CHECK(!has_severity(report, ma::Severity::Error));
  CHECK(report.cpu_type == ma::CPU_TYPE_ARM64);
  CHECK(report.segments.size() == 3u);
  CHECK(report.executable_sections.size() == 1u);
  CHECK(report.function_starts.size() == 3u);
  CHECK(report.has_main);
  const std::vector<uint64_t> expected = builder.function_vms();
  CHECK(report.function_starts == expected);
  CHECK(report.entry_vmaddr == builder.first_function_vm());
}

static void test_valid_x86_64() {
  mat::ImageConfig cfg;
  cfg.cpu_type = mat::ImageBuilder::CPU_X86_64;
  mat::ImageBuilder builder(cfg);
  const ma::Report report = ma::audit(builder.bytes());

  CHECK(report.ok());
  CHECK(report.cpu_type == ma::CPU_TYPE_X86_64);
  CHECK(report.function_starts.size() == 3u);
  CHECK(report.entry_vmaddr == builder.first_function_vm());
}

static void test_valid_with_dice() {
  mat::ImageConfig cfg;
  cfg.include_dice = true;
  const uint32_t island_offset = 0x04u + 4u * 6u; // after function #2
  cfg.dice_blob = mat::ImageBuilder::dice_entry(island_offset, 4u, 1u);
  mat::ImageBuilder builder(cfg);
  const ma::Report report = ma::audit(builder.bytes());

  CHECK(report.ok());
  CHECK(report.data_in_code.size() == 1u);
  CHECK(report.data_in_code[0].kind == 1u);
}

static void test_encrypted_cryptid_zero() {
  mat::ImageConfig cfg;
  cfg.include_encryption = true;
  cfg.cryptid = 0u;
  mat::ImageBuilder builder(cfg);
  const ma::Report report = ma::audit(builder.bytes());

  CHECK(report.ok());
  CHECK(report.has_encryption);
  CHECK(report.cryptid == 0u);
  CHECK(!has_code(report, "ENCRYPTED_NOT_DECRYPTED"));
}

// ---- ULEB128 attacks -------------------------------------------------------

static void test_uleb_overlong() {
  mat::ImageConfig cfg;
  cfg.fs_blob = std::vector<uint8_t>{0x80u, 0x00u, 0x00u};
  mat::ImageBuilder builder(cfg);
  const ma::Report report = ma::audit(builder.bytes());
  CHECK(has_code(report, "ULEB128_OVERLONG"));
  CHECK(!report.ok());
}

static void test_uleb_too_long() {
  mat::ImageConfig cfg;
  cfg.fs_blob = std::vector<uint8_t>{
      0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u,
      0x00u};
  mat::ImageBuilder builder(cfg);
  const ma::Report report = ma::audit(builder.bytes());
  CHECK(has_code(report, "ULEB128_TOO_LONG"));
}

static void test_uleb_overflow() {
  mat::ImageConfig cfg;
  cfg.fs_blob = std::vector<uint8_t>{
      0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x10u};
  mat::ImageBuilder builder(cfg);
  const ma::Report report = ma::audit(builder.bytes());
  CHECK(has_code(report, "ULEB128_OVERFLOW"));
}

static void test_uleb_truncated() {
  mat::ImageConfig cfg;
  cfg.fs_blob = std::vector<uint8_t>{0x10u, 0x80u};
  mat::ImageBuilder builder(cfg);
  const ma::Report report = ma::audit(builder.bytes());
  CHECK(has_code(report, "ULEB128_TRUNCATED"));
}

static void test_uleb_accumulation_wraparound() {
  mat::ImageConfig cfg;
  // delta such that __TEXT.vmaddr + delta wraps the 64-bit space.
  const uint64_t base = mat::ImageBuilder::TEXT_VM;
  const uint64_t delta = 0ull - base;
  cfg.fs_blob = mat::ImageBuilder::uleb(delta);
  cfg.fs_blob.push_back(0u);
  mat::ImageBuilder builder(cfg);
  const ma::Report report = ma::audit(builder.bytes());
  CHECK(has_code(report, "FUNCTION_STARTS_WRAPAROUND"));
}

static void test_uleb_missing_terminator() {
  mat::ImageConfig cfg;
  cfg.fs_blob = mat::ImageBuilder::uleb(0x08u);
  mat::ImageBuilder builder(cfg);
  const ma::Report report = ma::audit(builder.bytes());
  CHECK(has_code(report, "FUNCTION_STARTS_NOT_TERMINATED"));
}

// ---- Function boundary attacks ---------------------------------------------

static void test_function_start_in_data_segment() {
  mat::ImageConfig cfg;
  const uint64_t data_vm = mat::ImageBuilder::TEXT_VM + cfg.text_size;
  const uint64_t delta = data_vm - mat::ImageBuilder::TEXT_VM;
  cfg.fs_blob = mat::ImageBuilder::uleb(delta);
  cfg.fs_blob.push_back(0u);
  mat::ImageBuilder builder(cfg);
  const ma::Report report = ma::audit(builder.bytes());
  CHECK(has_code(report, "FUNCTION_START_NOT_EXECUTABLE"));
}

static void test_arm64_misaligned_function_start() {
  mat::ImageConfig cfg;
  cfg.cpu_type = mat::ImageBuilder::CPU_ARM64;
  cfg.fs_blob = mat::ImageBuilder::uleb(0x05u);
  cfg.fs_blob.push_back(0u);
  mat::ImageBuilder builder(cfg);
  const ma::Report report = ma::audit(builder.bytes());
  CHECK(has_code(report, "FUNCTION_START_MISALIGNED"));
}

static void test_entry_not_function_start() {
  mat::ImageBuilder builder(mat::ImageConfig{});
  // A gap offset inside __text that is not a declared function boundary.
  builder.patch_u64(builder.main_entryoff_slot(), 0x08u);
  const ma::Report report = ma::audit(builder.bytes());
  CHECK(has_code(report, "ENTRY_NOT_FUNCTION_START"));
}

static void test_entry_outside_text() {
  mat::ImageBuilder builder(mat::ImageConfig{});
  builder.patch_u64(builder.main_entryoff_slot(), 0x100000u);
  const ma::Report report = ma::audit(builder.bytes());
  CHECK(has_code(report, "ENTRY_OUTSIDE_TEXT"));
}

static void test_arm64_misaligned_entry() {
  mat::ImageBuilder builder(mat::ImageConfig{});
  builder.patch_u64(builder.main_entryoff_slot(), 0x03u);
  const ma::Report report = ma::audit(builder.bytes());
  CHECK(has_code(report, "ENTRY_MISALIGNED"));
}

// ---- LC_DATA_IN_CODE attacks -----------------------------------------------

static void test_dice_covers_function() {
  mat::ImageConfig cfg;
  cfg.include_dice = true;
  cfg.dice_blob = mat::ImageBuilder::dice_entry(0x04u, 8u, 1u);
  mat::ImageBuilder builder(cfg);
  const ma::Report report = ma::audit(builder.bytes());
  CHECK(has_code(report, "DATA_IN_CODE_COVERS_FUNCTION"));
}

static void test_dice_overlap() {
  mat::ImageConfig cfg;
  cfg.include_dice = true;
  std::vector<uint8_t> blob =
      mat::ImageBuilder::dice_entry(0x18u, 8u, 1u);
  const std::vector<uint8_t> second =
      mat::ImageBuilder::dice_entry(0x1cu, 8u, 2u);
  blob.insert(blob.end(), second.begin(), second.end());
  cfg.dice_blob = blob;
  mat::ImageBuilder builder(cfg);
  const ma::Report report = ma::audit(builder.bytes());
  CHECK(has_code(report, "DATA_IN_CODE_OVERLAP"));
}

static void test_dice_bad_kind() {
  mat::ImageConfig cfg;
  cfg.include_dice = true;
  cfg.dice_blob = mat::ImageBuilder::dice_entry(0x18u, 4u, 9u);
  mat::ImageBuilder builder(cfg);
  const ma::Report report = ma::audit(builder.bytes());
  CHECK(has_code(report, "DATA_IN_CODE_BAD_KIND"));
}

static void test_dice_outside_text() {
  mat::ImageConfig cfg;
  cfg.include_dice = true;
  cfg.dice_blob =
      mat::ImageBuilder::dice_entry(cfg.text_size - 1u, 8u, 1u);
  mat::ImageBuilder builder(cfg);
  const ma::Report report = ma::audit(builder.bytes());
  CHECK(has_code(report, "DATA_IN_CODE_OUTSIDE_TEXT"));
}

// ---- Encryption ------------------------------------------------------------

static void test_encrypted_cryptid_nonzero() {
  mat::ImageConfig cfg;
  cfg.include_encryption = true;
  cfg.cryptid = 7u;
  mat::ImageBuilder builder(cfg);
  const ma::Report report = ma::audit(builder.bytes());
  CHECK(report.cryptid == 7u);
  CHECK(has_code(report, "ENCRYPTED_NOT_DECRYPTED"));
  CHECK(!has_severity(report, ma::Severity::Error));
  CHECK(report.ok());
}

static void test_encryption_outside_text() {
  mat::ImageConfig cfg;
  cfg.include_encryption = true;
  cfg.cryptoff = 0x5000u; // absolute offset; end 0x9000 exceeds __TEXT
  cfg.cryptsize = 0x4000u;
  mat::ImageBuilder builder(cfg);
  const ma::Report report = ma::audit(builder.bytes());
  CHECK(has_code(report, "ENCRYPTION_OUTSIDE_TEXT"));
}

// ---- Structural validation -------------------------------------------------

static void test_bad_magic() {
  mat::ImageBuilder builder(mat::ImageConfig{});
  builder.mutable_bytes()[0] = 0x00u;
  const ma::Report report = ma::audit(builder.bytes());
  CHECK(has_code(report, "BAD_MAGIC"));
}

static void test_unsupported_cpu() {
  mat::ImageConfig cfg;
  cfg.cpu_type = 0x01000009u; // CPU_TYPE_POWERPC64
  mat::ImageBuilder builder(cfg);
  const ma::Report report = ma::audit(builder.bytes());
  CHECK(has_code(report, "UNSUPPORTED_CPU"));
}

static void test_truncated_header() {
  mat::ImageBuilder builder(mat::ImageConfig{});
  std::vector<uint8_t> truncated(builder.bytes().begin(),
                                 builder.bytes().begin() + 16u);
  const ma::Report report = ma::audit(truncated);
  CHECK(has_code(report, "MALFORMED_HEADER"));
}

static void test_segment_file_overlap() {
  mat::ImageBuilder builder(mat::ImageConfig{});
  std::vector<uint8_t>& image = builder.mutable_bytes();
  // Walk load commands and move __LINKEDIT's fileoff inside __TEXT.
  std::size_t off = 32u;
  const uint32_t ncmds =
      static_cast<uint32_t>(image[16]) |
      (static_cast<uint32_t>(image[17]) << 8) |
      (static_cast<uint32_t>(image[18]) << 16) |
      (static_cast<uint32_t>(image[19]) << 24);
  bool patched = false;
  for (uint32_t i = 0; i < ncmds; ++i) {
    const uint32_t cmd =
        static_cast<uint32_t>(image[off]) |
        (static_cast<uint32_t>(image[off + 1u]) << 8) |
        (static_cast<uint32_t>(image[off + 2u]) << 16) |
        (static_cast<uint32_t>(image[off + 3u]) << 24);
    const uint32_t cmdsize =
        static_cast<uint32_t>(image[off + 4u]) |
        (static_cast<uint32_t>(image[off + 5u]) << 8) |
        (static_cast<uint32_t>(image[off + 6u]) << 16) |
        (static_cast<uint32_t>(image[off + 7u]) << 24);
    if (cmd == mat::ImageBuilder::LC_SEGMENT_64 &&
        image[off + 8u] == '_' && image[off + 9u] == '_' &&
        image[off + 10u] == 'L') {
      builder.patch_u64(off + 40u, 0x4100u); // inside __TEXT file range
      patched = true;
      break;
    }
    off += cmdsize;
  }
  CHECK(patched);
  const ma::Report report = ma::audit(image);
  CHECK(has_code(report, "SEGMENT_FILE_OVERLAP"));
}

static void test_linkedit_outside_segment() {
  mat::ImageBuilder builder(mat::ImageConfig{});
  // Point LC_FUNCTION_STARTS payload outside the whole file.
  builder.patch_u32(builder.fs_dataoff_slot(), 0xffffff00u);
  const ma::Report report = ma::audit(builder.bytes());
  CHECK(has_code(report, "LINKEDIT_OUT_OF_BOUNDS"));
}

// ---- Hidden code gap -------------------------------------------------------

static void test_hidden_gap_detection() {
  mat::ImageBuilder builder(mat::ImageConfig{});
  std::vector<uint8_t>& image = builder.mutable_bytes();
  // Write a 32-byte run of non-NOP bytes beyond the last declared function
  // but still inside the __text section bounds.
  const std::size_t cave =
      static_cast<std::size_t>(builder.text_section_off()) + 0x30u;
  for (std::size_t i = 0; i < 32u; ++i) {
    image[cave + i] = static_cast<uint8_t>(0xccu); // int3
  }
  ma::Options options;
  options.hidden_gap_threshold = 16u;
  const ma::Report report = ma::audit(builder.bytes(), options);
  CHECK(has_code(report, "HIDDEN_CODE_GAP"));
}

static void test_padding_not_flagged() {
  mat::ImageBuilder builder(mat::ImageConfig{});
  std::vector<uint8_t>& image = builder.mutable_bytes();
  const std::size_t cave =
      static_cast<std::size_t>(builder.text_section_off()) + 0x30u;
  for (std::size_t i = 0; i < 32u; i += 4u) {
    image[cave + i] = 0x1fu;
    image[cave + i + 1u] = 0x20u;
    image[cave + i + 2u] = 0x03u;
    image[cave + i + 3u] = 0xd5u; // ARM64 NOP
  }
  ma::Options options;
  options.hidden_gap_threshold = 16u;
  const ma::Report report = ma::audit(builder.bytes(), options);
  CHECK(!has_code(report, "HIDDEN_CODE_GAP"));
}

// ---- File IO ---------------------------------------------------------------

static void test_audit_file() {
  mat::ImageBuilder builder(mat::ImageConfig{});
  std::filesystem::path dir =
      std::getenv("TMPDIR") != nullptr ? std::filesystem::path(
                                             std::getenv("TMPDIR"))
                                       : std::filesystem::temp_directory_path();
  const std::filesystem::path path = dir / "macho_audit_sample.bin";
  {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(builder.bytes().data()),
              static_cast<std::streamsize>(builder.bytes().size()));
  }
  const ma::Report report = ma::audit_file(path.string());
  CHECK(report.ok());
  CHECK(report.function_starts.size() == 3u);
  std::filesystem::remove(path);

  const ma::Report missing = ma::audit_file((dir / "no_such_file").string());
  CHECK(has_code(missing, "IO_ERROR"));
}

int main() {
  run("valid_arm64", test_valid_arm64);
  run("valid_x86_64", test_valid_x86_64);
  run("valid_with_dice", test_valid_with_dice);
  run("encrypted_cryptid_zero", test_encrypted_cryptid_zero);
  run("uleb_overlong", test_uleb_overlong);
  run("uleb_too_long", test_uleb_too_long);
  run("uleb_overflow", test_uleb_overflow);
  run("uleb_truncated", test_uleb_truncated);
  run("uleb_accumulation_wraparound", test_uleb_accumulation_wraparound);
  run("uleb_missing_terminator", test_uleb_missing_terminator);
  run("function_start_in_data_segment", test_function_start_in_data_segment);
  run("arm64_misaligned_function_start",
      test_arm64_misaligned_function_start);
  run("entry_not_function_start", test_entry_not_function_start);
  run("entry_outside_text", test_entry_outside_text);
  run("arm64_misaligned_entry", test_arm64_misaligned_entry);
  run("dice_covers_function", test_dice_covers_function);
  run("dice_overlap", test_dice_overlap);
  run("dice_bad_kind", test_dice_bad_kind);
  run("dice_outside_text", test_dice_outside_text);
  run("encrypted_cryptid_nonzero", test_encrypted_cryptid_nonzero);
  run("encryption_outside_text", test_encryption_outside_text);
  run("bad_magic", test_bad_magic);
  run("unsupported_cpu", test_unsupported_cpu);
  run("truncated_header", test_truncated_header);
  run("segment_file_overlap", test_segment_file_overlap);
  run("linkedit_outside_segment", test_linkedit_outside_segment);
  run("hidden_gap_detection", test_hidden_gap_detection);
  run("padding_not_flagged", test_padding_not_flagged);
  run("audit_file", test_audit_file);

  std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
