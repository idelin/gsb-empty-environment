// vdex_audit 单元测试：自带最小测试框架与 VDEX 样本构造器，
// 不依赖 GoogleTest 等外部库（满足“仅标准库”的交付约束）。
//
// 覆盖：
//   * 合法 021 / 027 构造样本（必须 safe）
//   * 32 位偏移回绕、节区重叠、节区与头部重叠、重复 section_kind
//   * DEX 切片越界（021/027）、校验和数量不匹配、Quickening 负/越界偏移
//   * verifier_deps_size 内存预分配炸弹
//   * 魔数/版本/截断等头部异常、文件路径 API、区间工具、随机变异健壮性

#include "vdex_audit/vdex_audit.hpp"

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <string>
#include <vector>

using namespace vdex_audit;

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                                 \
  do {                                                                              \
    ++g_checks;                                                                     \
    if (!(cond)) {                                                                  \
      ++g_failures;                                                                \
      std::cerr << "[FAIL] " << __FILE__ << ':' << __LINE__ << " CHECK(" #cond ")\n"; \
    }                                                                               \
  } while (0)

#define CHECK_EQ(a, b)                                                              \
  do {                                                                              \
    ++g_checks;                                                                     \
    auto check_actual_ = (a);                                                       \
    auto check_expected_ = (b);                                                    \
    if (!(check_actual_ == check_expected_)) {                                     \
      ++g_failures;                                                                \
      std::cerr << "[FAIL] " << __FILE__ << ':' << __LINE__ << " CHECK_EQ(" #a      \
                  ", " #b ") actual=" << check_actual_                              \
                  << " expected=" << check_expected_ << '\n';                       \
    }                                                                               \
  } while (0)

// 小端字节缓冲构造/补丁工具。
class Buffer {
 public:
  std::vector<uint8_t> bytes;

  Buffer() = default;
  explicit Buffer(std::vector<uint8_t> initial) : bytes(std::move(initial)) {}

  std::size_t size() const { return bytes.size(); }
  uint8_t* data() { return bytes.data(); }
  const uint8_t* data() const { return bytes.data(); }

  void push_u8(uint8_t value) { bytes.push_back(value); }

  void push_u32(uint32_t value) {
    bytes.push_back(static_cast<uint8_t>(value & 0xFFu));
    bytes.push_back(static_cast<uint8_t>((value >> 8) & 0xFFu));
    bytes.push_back(static_cast<uint8_t>((value >> 16) & 0xFFu));
    bytes.push_back(static_cast<uint8_t>((value >> 24) & 0xFFu));
  }

  void append(const void* data, std::size_t length) {
    const auto* p = static_cast<const uint8_t*>(data);
    bytes.insert(bytes.end(), p, p + length);
  }

  void append_string(const char* text) { append(text, std::strlen(text)); }

  void fill_zeros(std::size_t count) { bytes.insert(bytes.end(), count, 0); }

  void resize(std::size_t new_size, uint8_t fill = 0) {
    bytes.resize(new_size, fill);
  }

  void patch_u32(std::size_t offset, uint32_t value) {
    CHECK(offset + 4 <= bytes.size());
    bytes[offset + 0] = static_cast<uint8_t>(value & 0xFFu);
    bytes[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
    bytes[offset + 2] = static_cast<uint8_t>((value >> 16) & 0xFFu);
    bytes[offset + 3] = static_cast<uint8_t>((value >> 24) & 0xFFu);
  }

  void patch_bytes(std::size_t offset, const void* data, std::size_t length) {
    CHECK(offset + length <= bytes.size());
    std::memcpy(bytes.data() + offset, data, length);
  }

  std::vector<uint8_t> take() { return std::move(bytes); }
};

void write_entry(Buffer& b, std::size_t entry_offset, uint32_t kind,
                 uint32_t section_offset, uint32_t section_size) {
  b.patch_u32(entry_offset + 0, kind);
  b.patch_u32(entry_offset + 4, section_offset);
  b.patch_u32(entry_offset + 8, section_size);
}

// 构造一个结构上自洽的最小 DEX 映像（仅写入审计关心的头字段）。
std::vector<uint8_t> make_minimal_dex(uint32_t file_size) {
  Buffer dex;
  dex.resize(file_size, 0);
  dex.patch_bytes(0, "dex\n035\0", 8);  // DEX_FILE_MAGIC
  dex.patch_u32(0x20, file_size);       // header_item.file_size
  dex.patch_u32(0x24, 0x70);            // header_size = 112
  dex.patch_u32(0x28, 0x12345678u);     // endian_tag
  return dex.take();
}

const Finding* require_code(const Report& report, VulnCode code,
                           uint64_t expected_offset) {
  const Finding* finding = report.first(code);
  if (finding == nullptr) {
    std::cerr << "[FAIL] expected finding " << vulnCodeName(code)
              << " but report has " << report.findings.size() << " findings:\n"
              << formatReport(report);
    ++g_failures;
    return nullptr;
  }
  ++g_checks;
  if (finding->offset != expected_offset) {
    ++g_failures;
    std::cerr << "[FAIL] " << vulnCodeName(code)
              << " offset=" << finding->offset
              << " expected=" << expected_offset << "\n";
  }
  return finding;
}

void write_file(const std::filesystem::path& path,
                const std::vector<uint8_t>& data) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  CHECK(out.is_open());
  out.write(reinterpret_cast<const char*>(data.data()),
            static_cast<std::streamsize>(data.size()));
  CHECK(out.good());
}

// ---------------------------------------------------------------------------
// 合法 021 样本（布局偏移与库实现严格对应）
// ---------------------------------------------------------------------------
struct Valid021Layout {
  static constexpr uint64_t HEADER = 32;
  static constexpr uint32_t DEX_COUNT = 2;
  static constexpr uint32_t DEX_SIZE_EACH = 128;
  static constexpr uint64_t CHECKSUM_OFF = 32;
  static constexpr uint64_t DEX_OFF = 40;          // 32 + 2*4
  static constexpr uint64_t DEX0_OFF = 40;
  static constexpr uint64_t DEX1_OFF = 168;        // 40 + 128
  static constexpr uint32_t DEX_BLOCK_SIZE = 256; // 2*128
  static constexpr uint64_t DEX_END = 296;
  static constexpr uint64_t Q_OFF = 296;
  static constexpr uint32_t Q_TABLE_BYTES = 8;     // 2 个 u32 表项
  static constexpr uint32_t Q_PAYLOAD_BYTES = 16;  // 2 条 8 字节记录
  static constexpr uint32_t Q_SIZE = 24;
  static constexpr uint64_t DEPS_OFF = 320;
  static constexpr uint32_t DEPS_SIZE = 16;
  static constexpr uint64_t FILE_SIZE = 336;
  static constexpr uint64_t DEX0_FILE_SIZE_FIELD = DEX0_OFF + 0x20;  // 72
  static constexpr uint64_t Q_ENTRY0_OFF = Q_OFF + 0;                // 296
  static constexpr uint64_t Q_ENTRY1_OFF = Q_OFF + 4;                // 300
};

static_assert(Valid021Layout::DEX_OFF ==
                  Valid021Layout::CHECKSUM_OFF +
                      Valid021Layout::DEX_COUNT * 4u,
              "021 checksum array must follow the 32-byte header");
static_assert(Valid021Layout::DEX1_OFF ==
                  Valid021Layout::DEX0_OFF + Valid021Layout::DEX_SIZE_EACH,
              "021 DEX slices are packed sequentially");
static_assert(Valid021Layout::DEX_END ==
                  Valid021Layout::DEX1_OFF + Valid021Layout::DEX_SIZE_EACH,
              "021 DEX block end");
static_assert(Valid021Layout::Q_OFF == Valid021Layout::DEX_END,
              "021 quickening block follows the DEX block");
static_assert(Valid021Layout::Q_SIZE ==
                  Valid021Layout::Q_TABLE_BYTES +
                      Valid021Layout::Q_PAYLOAD_BYTES,
              "021 quickening block = table + payload");
static_assert(Valid021Layout::DEPS_OFF ==
                  Valid021Layout::Q_OFF + Valid021Layout::Q_SIZE,
              "021 verifier deps follow quickening");
static_assert(Valid021Layout::FILE_SIZE ==
                  Valid021Layout::DEPS_OFF + Valid021Layout::DEPS_SIZE,
              "021 sample total size");

std::vector<uint8_t> make_valid_021() {
  Buffer b;
  b.fill_zeros(Valid021Layout::HEADER);  // 32 字节头占位

  b.patch_bytes(0, "vdex", 4);
  b.patch_bytes(4, "021\0", 4);                 // 真实 ASCII 版本标签
  b.patch_bytes(8, "002\0", 4);                 // dex_section_version
  b.patch_u32(12, Valid021Layout::DEX_COUNT);    // number_of_dex_files
  b.patch_u32(16, Valid021Layout::DEPS_SIZE);     // verifier_deps_size
  b.patch_u32(20, Valid021Layout::DEX_BLOCK_SIZE);  // dex_size
  b.patch_u32(24, 0);                            // dex_shared_data_size
  b.patch_u32(28, Valid021Layout::Q_SIZE);       // quickening_info_size

  // 校验和数组 N*u32 @32
  b.push_u32(0x11111111u);
  b.push_u32(0x22222222u);
  CHECK_EQ(b.size(), Valid021Layout::DEX_OFF);

  // DEX 映像块
  std::vector<uint8_t> dex0 = make_minimal_dex(Valid021Layout::DEX_SIZE_EACH);
  std::vector<uint8_t> dex1 = make_minimal_dex(Valid021Layout::DEX_SIZE_EACH);
  b.append(dex0.data(), dex0.size());
  b.append(dex1.data(), dex1.size());
  CHECK_EQ(b.size(), Valid021Layout::Q_OFF);

  // Quickening 块：偏移表（相对载荷起点）+ 两条 8 字节记录
  b.push_u32(0);   // entry0 -> payload+0
  b.push_u32(8);   // entry1 -> payload+8
  b.push_u32(0x51515151u);
  b.push_u32(0x00000000u);  // record0
  b.push_u32(0x52525252u);
  b.push_u32(0x00000001u);  // record1
  CHECK_EQ(b.size(), Valid021Layout::DEPS_OFF);

  // Verifier deps 载荷
  const char deps_payload[Valid021Layout::DEPS_SIZE] = {
      'V', 'D', 'E', 'P', '_', 'D', 'A', 'T', 'A', 0, 0, 0, 0, 0, 0, 0};
  b.append(deps_payload, sizeof(deps_payload));
  CHECK_EQ(b.size(), Valid021Layout::FILE_SIZE);
  return b.take();
}

// ---------------------------------------------------------------------------
// 合法 027 样本
// ---------------------------------------------------------------------------
struct Valid027Layout {
  static constexpr uint64_t HEADER = 12;
  static constexpr uint32_t SECTION_COUNT = 4;
  static constexpr uint64_t TABLE_END = 60;  // 12 + 4*12
  static constexpr uint64_t CHECKSUM_OFF = 64;
  static constexpr uint32_t CHECKSUM_SIZE = 8;
  static constexpr uint64_t DEX_OFF = 72;
  static constexpr uint32_t DEX_SIZE_EACH = 128;
  static constexpr uint64_t DEX0_OFF = 72;
  static constexpr uint64_t DEX1_OFF = 200;
  static constexpr uint64_t Q_TABLE_OFF = 328;
  static constexpr uint32_t Q_BLOCK_SIZE = 24;  // 8 表 + 16 载荷
  static constexpr uint32_t DEX_SECTION_SIZE = 280;  // 72 -> 352
  static constexpr uint64_t DEX_END = 352;
  static constexpr uint64_t DEPS_OFF = 352;
  static constexpr uint32_t DEPS_SIZE = 16;
  static constexpr uint64_t LUT_OFF = 368;
  static constexpr uint32_t LUT_SIZE = 8;
  static constexpr uint64_t FILE_SIZE = 376;
  static constexpr uint64_t DEX0_FILE_SIZE_FIELD = DEX0_OFF + 0x20;  // 104
  // 节区表项字段偏移
  static constexpr uint64_t CS_ENTRY = 12;   // kind@12 off@16 size@20
  static constexpr uint64_t DEX_ENTRY = 24;  // kind@24 off@28 size@32
  static constexpr uint64_t DEPS_ENTRY = 36; // kind@36 off@40 size@44
  static constexpr uint64_t LUT_ENTRY = 48;  // kind@48 off@52 size@56
};

static_assert(Valid027Layout::TABLE_END ==
                  Valid027Layout::HEADER +
                      Valid027Layout::SECTION_COUNT * 12u,
              "027 section table size");
static_assert(Valid027Layout::CHECKSUM_OFF == Valid027Layout::TABLE_END + 4,
              "027 first section is 4-byte aligned");
static_assert(Valid027Layout::DEX_OFF ==
                  Valid027Layout::CHECKSUM_OFF + Valid027Layout::CHECKSUM_SIZE,
              "027 checksum section abuts dex section");
static_assert(Valid027Layout::DEX1_OFF ==
                  Valid027Layout::DEX0_OFF + Valid027Layout::DEX_SIZE_EACH,
              "027 DEX slices packed");
static_assert(Valid027Layout::Q_TABLE_OFF ==
                  Valid027Layout::DEX1_OFF + Valid027Layout::DEX_SIZE_EACH,
              "027 quickening table follows the second DEX");
static_assert(Valid027Layout::DEX_SECTION_SIZE ==
                  Valid027Layout::Q_TABLE_OFF + Valid027Layout::Q_BLOCK_SIZE -
                      Valid027Layout::DEX_OFF,
              "027 dex section spans slices + quickening");
static_assert(Valid027Layout::DEX_END ==
                  Valid027Layout::DEX_OFF + Valid027Layout::DEX_SECTION_SIZE,
              "027 dex section end");
static_assert(Valid027Layout::DEPS_OFF == Valid027Layout::DEX_END,
              "027 deps section abuts dex section");
static_assert(Valid027Layout::LUT_OFF ==
                  Valid027Layout::DEPS_OFF + Valid027Layout::DEPS_SIZE,
              "027 lut section abuts deps section");
static_assert(Valid027Layout::FILE_SIZE ==
                  Valid027Layout::LUT_OFF + Valid027Layout::LUT_SIZE,
              "027 sample total size");

std::vector<uint8_t> make_valid_027() {
  Buffer b;
  b.fill_zeros(Valid027Layout::HEADER +
               Valid027Layout::SECTION_COUNT * 12);  // 头 + 节区表占位 -> 60
  b.fill_zeros(4);                                    // 4 字节对齐 -> 64
  CHECK_EQ(b.size(), Valid027Layout::CHECKSUM_OFF);

  b.patch_bytes(0, "vdex", 4);
  b.patch_bytes(4, "027\0", 4);
  b.patch_u32(8, Valid027Layout::SECTION_COUNT);

  // kChecksumSection @64, size 8（2 个校验和）
  b.push_u32(0xA1A1A1A1u);
  b.push_u32(0xB2B2B2B2u);
  CHECK_EQ(b.size(), Valid027Layout::DEX_OFF);

  // kDexFileSection @72：两个 DEX + Quickening 表/载荷
  std::vector<uint8_t> dex0 = make_minimal_dex(Valid027Layout::DEX_SIZE_EACH);
  std::vector<uint8_t> dex1 = make_minimal_dex(Valid027Layout::DEX_SIZE_EACH);
  b.append(dex0.data(), dex0.size());
  b.append(dex1.data(), dex1.size());
  CHECK_EQ(b.size(), Valid027Layout::Q_TABLE_OFF);
  b.push_u32(0);  // q entry0 -> payload+0
  b.push_u32(8);  // q entry1 -> payload+8
  b.push_u32(0x61616161u);
  b.push_u32(0u);
  b.push_u32(0x62626262u);
  b.push_u32(1u);
  CHECK_EQ(b.size(), Valid027Layout::DEPS_OFF);

  // kVerifierDepsSection @352, size 16
  b.push_u32(0xD3D3D3D3u);
  b.push_u32(0xD4D4D4D4u);
  b.push_u32(0xD5D5D5D5u);
  b.push_u32(0xD6D6D6D6u);
  CHECK_EQ(b.size(), Valid027Layout::LUT_OFF);

  // kTypeLookupTableSection @368, size 8
  b.push_u32(0x74797065u);  // "etyp"（小端 "type"）
  b.push_u32(0x00000000u);
  CHECK_EQ(b.size(), Valid027Layout::FILE_SIZE);

  write_entry(b, Valid027Layout::CS_ENTRY, 0 /*kChecksumSection*/,
              Valid027Layout::CHECKSUM_OFF, Valid027Layout::CHECKSUM_SIZE);
  write_entry(b, Valid027Layout::DEX_ENTRY, 1 /*kDexFileSection*/,
              Valid027Layout::DEX_OFF, Valid027Layout::DEX_SECTION_SIZE);
  write_entry(b, Valid027Layout::DEPS_ENTRY, 2 /*kVerifierDepsSection*/,
              Valid027Layout::DEPS_OFF, Valid027Layout::DEPS_SIZE);
  write_entry(b, Valid027Layout::LUT_ENTRY, 3 /*kTypeLookupTableSection*/,
              Valid027Layout::LUT_OFF, Valid027Layout::LUT_SIZE);
  return b.take();
}

// ---------------------------------------------------------------------------
// 畸形样本构造
// ---------------------------------------------------------------------------

// 攻击 (1)：section_offset + section_size 的 u32 加法回绕。
std::vector<uint8_t> make_wrap_offset_027() {
  Buffer b;
  b.resize(64, 0);
  b.patch_bytes(0, "vdex", 4);
  b.patch_bytes(4, "027\0", 4);
  b.patch_u32(8, 1);  // number_of_sections = 1
  write_entry(b, 12, 1 /*dex*/, 0xFFFF0000u, 0x00020000u);
  // 0xFFFF0000 + 0x00020000 = 0x100010000 -> u32 回绕为 0x00010000
  return b.take();
}

// 攻击 (2a)：两个节区区间互相重叠。
std::vector<uint8_t> make_section_overlap_027() {
  Buffer b;
  b.resize(200, 0);
  b.patch_bytes(0, "vdex", 4);
  b.patch_bytes(4, "027\0", 4);
  b.patch_u32(8, 2);
  write_entry(b, 12, 0 /*checksum*/, 64, 64);   // [64,128)
  write_entry(b, 24, 3 /*type lookup*/, 96, 64); // [96,160) 与前者重叠
  return b.take();
}

// 攻击 (2b)：节区区间与头部/节区表区域 [0,24) 重叠。
std::vector<uint8_t> make_section_overlaps_header_027() {
  Buffer b;
  b.resize(64, 0);
  b.patch_bytes(0, "vdex", 4);
  b.patch_bytes(4, "027\0", 4);
  b.patch_u32(8, 1);
  write_entry(b, 12, 0 /*checksum*/, 20, 8);  // [20,28) 侵入表头
  return b.take();
}

// 攻击 (2c)：同一单值 kind（kDexFileSection=1）重复声明。
std::vector<uint8_t> make_duplicate_kind_027() {
  std::vector<uint8_t> bytes = make_valid_027();
  Buffer b(std::move(bytes));
  b.patch_u32(Valid027Layout::DEPS_ENTRY + 0, 1);  // 原 kVerifierDeps -> kDexFile
  return b.take();
}

// 攻击 (3a)：021 内嵌 DEX 头 file_size 越出 DEX 节边界。
std::vector<uint8_t> make_dex_slice_oob_021() {
  std::vector<uint8_t> bytes = make_valid_021();
  Buffer b(std::move(bytes));
  b.patch_u32(Valid021Layout::DEX0_FILE_SIZE_FIELD, 0x00010000u);  // 64KiB
  return b.take();
}

// 攻击 (3a')：027 同样的 DEX 切片越界。
std::vector<uint8_t> make_dex_slice_oob_027() {
  std::vector<uint8_t> bytes = make_valid_027();
  Buffer b(std::move(bytes));
  b.patch_u32(Valid027Layout::DEX0_FILE_SIZE_FIELD, 0x00010000u);
  return b.take();
}

// 攻击 (3b)：027 checksum 节大小不是 4 的倍数。
std::vector<uint8_t> make_checksum_size_bad_027() {
  std::vector<uint8_t> bytes = make_valid_027();
  Buffer b(std::move(bytes));
  b.patch_u32(Valid027Layout::CS_ENTRY + 8, 6);  // section_size=6
  return b.take();
}

// 攻击 (3c)：checksum 数组只声明 1 个校验和，但 DEX 节内有 2 个 DEX。
std::vector<uint8_t> make_checksum_count_mismatch_027() {
  std::vector<uint8_t> bytes = make_valid_027();
  Buffer b(std::move(bytes));
  b.patch_u32(Valid027Layout::CS_ENTRY + 8, 4);  // 1 个 u32
  return b.take();
}

// 攻击 (4a)：Quickening 表项为负偏移（0xFFFFFFFE -> int32 -2）。
std::vector<uint8_t> make_quickening_negative_021() {
  std::vector<uint8_t> bytes = make_valid_021();
  Buffer b(std::move(bytes));
  b.patch_u32(Valid021Layout::Q_ENTRY0_OFF, 0xFFFFFFFEu);
  return b.take();
}

// 攻击 (4b)：Quickening 表项指向载荷之外。
std::vector<uint8_t> make_quickening_oob_021() {
  std::vector<uint8_t> bytes = make_valid_021();
  Buffer b(std::move(bytes));
  b.patch_u32(Valid021Layout::Q_ENTRY1_OFF, 0x00001000u);
  return b.take();
}

// 攻击 (4c)：021 verifier_deps_size 声明为 0xFFFFFFFF（预分配炸弹）。
std::vector<uint8_t> make_deps_bomb_021() {
  std::vector<uint8_t> bytes = make_valid_021();
  Buffer b(std::move(bytes));
  b.patch_u32(16, 0xFFFFFFFFu);  // 头部 verifier_deps_size 字段
  return b.take();
}

std::vector<uint8_t> make_bad_magic() {
  Buffer b;
  b.resize(32, 0);
  b.patch_bytes(0, "xxxx", 4);
  b.patch_bytes(4, "021\0", 4);
  return b.take();
}

std::vector<uint8_t> make_unsupported_version() {
  std::vector<uint8_t> bytes = make_valid_021();
  Buffer b(std::move(bytes));
  b.patch_bytes(4, "020\0", 4);
  return b.take();
}

std::vector<uint8_t> make_truncated_021_header() {
  Buffer b;
  b.resize(16, 0);
  b.patch_bytes(0, "vdex", 4);
  b.patch_bytes(4, "021\0", 4);
  b.patch_u32(8, 2);
  return b.take();
}

// 以小端 u32 数值编码版本号（21），验证解析器的宽容解码。
std::vector<uint8_t> make_valid_021_numeric_version() {
  std::vector<uint8_t> bytes = make_valid_021();
  Buffer b(std::move(bytes));
  b.patch_u32(4, 21);
  return b.take();
}

void dump_canonical_samples(const std::filesystem::path& dir) {
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  write_file(dir / "valid021.vdex", make_valid_021());
  write_file(dir / "valid027.vdex", make_valid_027());
  write_file(dir / "wrap_offset027.vdex", make_wrap_offset_027());
  write_file(dir / "section_overlap027.vdex", make_section_overlap_027());
  write_file(dir / "overlap_header027.vdex", make_section_overlaps_header_027());
  write_file(dir / "duplicate_kind027.vdex", make_duplicate_kind_027());
  write_file(dir / "dex_oob021.vdex", make_dex_slice_oob_021());
  write_file(dir / "dex_oob027.vdex", make_dex_slice_oob_027());
  write_file(dir / "checksum_bad_size027.vdex", make_checksum_size_bad_027());
  write_file(dir / "checksum_mismatch027.vdex",
             make_checksum_count_mismatch_027());
  write_file(dir / "quickening_negative021.vdex",
             make_quickening_negative_021());
  write_file(dir / "quickening_oob021.vdex", make_quickening_oob_021());
  write_file(dir / "deps_bomb021.vdex", make_deps_bomb_021());
}

// ---------------------------------------------------------------------------
// 测试用例
// ---------------------------------------------------------------------------

void test_valid_021_passes() {
  std::cout << "  - valid 021 sample is safe\n";
  Report report = auditBytes(make_valid_021());
  CHECK_EQ(static_cast<uint32_t>(report.version),
           static_cast<uint32_t>(VersionTag::V021));
  CHECK_EQ(report.number_of_dex_files, 2u);
  CHECK_EQ(report.verifier_deps_size, 16u);
  CHECK(report.safe);
  CHECK_EQ(report.findings.size(), 0u);
  if (!report.safe) std::cerr << formatReport(report);

  Report numeric = auditBytes(make_valid_021_numeric_version());
  CHECK(numeric.safe);
  CHECK_EQ(static_cast<uint32_t>(numeric.version),
           static_cast<uint32_t>(VersionTag::V021));
}

void test_valid_027_passes() {
  std::cout << "  - valid 027 sample is safe\n";
  Report report = auditBytes(make_valid_027());
  CHECK_EQ(static_cast<uint32_t>(report.version),
           static_cast<uint32_t>(VersionTag::V027));
  CHECK_EQ(report.number_of_sections, 4u);
  CHECK_EQ(report.number_of_dex_files, 2u);
  CHECK(report.safe);
  CHECK_EQ(report.findings.size(), 0u);
  if (!report.safe) std::cerr << formatReport(report);
}

void test_wrap_offset_detected() {
  std::cout << "  - u32 offset wrap detected with exact offset\n";
  Report report = auditBytes(make_wrap_offset_027());
  CHECK(!report.safe);
  const Finding* f = require_code(report, VulnCode::SectionOffsetWrap32, 16);
  if (f) {
    CHECK_EQ(f->value, 0xFFFF0000u);
    CHECK_EQ(f->length, 0x00020000u);
  }
  // 未解绕后的区间同样超出 64 字节文件。
  CHECK(report.has(VulnCode::SectionOutOfBounds));
}

void test_section_overlap_detected() {
  std::cout << "  - overlapping sections detected with exact offset\n";
  Report report = auditBytes(make_section_overlap_027());
  CHECK(!report.safe);
  require_code(report, VulnCode::SectionOverlap, 28);  // 第 2 项 offset 字段
}

void test_section_overlaps_header_detected() {
  std::cout << "  - section/header overlap detected\n";
  Report report = auditBytes(make_section_overlaps_header_027());
  CHECK(!report.safe);
  require_code(report, VulnCode::SectionOverlapsHeader, 16);
}

void test_duplicate_kind_detected() {
  std::cout << "  - duplicate section_kind detected with exact offset\n";
  Report report = auditBytes(make_duplicate_kind_027());
  CHECK(!report.safe);
  const Finding* f =
      require_code(report, VulnCode::DuplicateSectionKind,
                   Valid027Layout::DEPS_ENTRY + 0);  // kind 字段 @36
  if (f) CHECK_EQ(f->value, 1u);
}

void test_dex_slice_oob_detected() {
  std::cout << "  - DEX slice out of section detected (021 & 027)\n";
  Report r21 = auditBytes(make_dex_slice_oob_021());
  CHECK(!r21.safe);
  require_code(r21, VulnCode::DexSliceOutOfSection,
               Valid021Layout::DEX0_FILE_SIZE_FIELD);

  Report r27 = auditBytes(make_dex_slice_oob_027());
  CHECK(!r27.safe);
  require_code(r27, VulnCode::DexSliceOutOfSection,
               Valid027Layout::DEX0_FILE_SIZE_FIELD);
}

void test_checksum_count_mismatch_detected() {
  std::cout << "  - checksum array / dex count mismatch detected\n";
  Report bad_size = auditBytes(make_checksum_size_bad_027());
  CHECK(!bad_size.safe);
  require_code(bad_size, VulnCode::ChecksumArraySizeMismatch,
               Valid027Layout::CS_ENTRY + 8);

  Report count_mismatch = auditBytes(make_checksum_count_mismatch_027());
  CHECK(!count_mismatch.safe);
  require_code(count_mismatch, VulnCode::ChecksumArraySizeMismatch,
               Valid027Layout::CS_ENTRY + 8);
}

void test_quickening_offset_attacks_detected() {
  std::cout << "  - quickening negative / out-of-bounds offsets detected\n";
  Report neg = auditBytes(make_quickening_negative_021());
  CHECK(!neg.safe);
  const Finding* nf = require_code(neg, VulnCode::QuickeningOffsetNegative,
                                   Valid021Layout::Q_ENTRY0_OFF);
  if (nf) CHECK_EQ(nf->value, 0xFFFFFFFEu);

  Report oob = auditBytes(make_quickening_oob_021());
  CHECK(!oob.safe);
  require_code(oob, VulnCode::QuickeningOffsetOutOfBounds,
               Valid021Layout::Q_ENTRY1_OFF);
}

void test_deps_bomb_detected() {
  std::cout << "  - verifier_deps_size preallocation bomb detected\n";
  Report report = auditBytes(make_deps_bomb_021());
  CHECK(!report.safe);
  const Finding* f =
      require_code(report, VulnCode::VerifierDepsSizeBomb, 16);
  if (f) {
    CHECK_EQ(f->value, 0xFFFFFFFFu);
    CHECK(f->length < 336u);  // 剩余字节远小于声明值
  }
  // 合法样本的 deps 大小恰好等于剩余，绝不能误报炸弹。
  Report valid = auditBytes(make_valid_021());
  CHECK(!valid.has(VulnCode::VerifierDepsSizeBomb));
  CHECK(valid.safe);
}

void test_header_anomalies() {
  std::cout << "  - bad magic / version / truncation / tiny file\n";
  Report magic = auditBytes(make_bad_magic());
  CHECK(!magic.safe);
  require_code(magic, VulnCode::BadMagic, 0);

  Report version = auditBytes(make_unsupported_version());
  CHECK(!version.safe);
  require_code(version, VulnCode::UnsupportedVersion, 4);

  Report truncated = auditBytes(make_truncated_021_header());
  CHECK(!truncated.safe);
  CHECK(truncated.has(VulnCode::HeaderTruncated));

  Report tiny = audit(nullptr, 0);
  CHECK(!tiny.safe);
  require_code(tiny, VulnCode::FileTooShort, 0);

  std::vector<uint8_t> three = {'v', 'd', 'e'};
  Report three_report = auditBytes(three);
  CHECK(three_report.has(VulnCode::FileTooShort));
}

void test_range_helper_and_formatting() {
  std::cout << "  - range overlap helper and structured formatting\n";
  CHECK(rangesOverlap(0, 10, 5, 10));    // [0,10) vs [5,15)
  CHECK(!rangesOverlap(5, 10, 0, 5));    // [0,5) 与 [5,15) 首尾相接合法
  CHECK(!rangesOverlap(0, 0, 0, 10));    // 零长度
  CHECK(!rangesOverlap(100, 10, 0, 10));
  CHECK(rangesOverlap(0xFFFF0000ULL, 0x00020000ULL, 0xFFFFFFF0ULL, 0x100ULL));
  CHECK(!rangesOverlap(0xFFFF0000ULL, 0x00020000ULL, 0x10000ULL, 4));

  Report bomb = auditBytes(make_deps_bomb_021());
  std::string line = formatFinding(*bomb.first(VulnCode::VerifierDepsSizeBomb));
  CHECK(line.find("VDEX-40") != std::string::npos);
  CHECK(line.find("VerifierDepsSizeBomb") != std::string::npos);
  CHECK(line.find("offset=16") != std::string::npos);
  CHECK(std::string(vulnCodeName(VulnCode::SectionOverlap)).size() > 0);
  CHECK(std::string(vulnCodeDescription(VulnCode::SectionOffsetWrap32)).size() > 0);

  Report safe = auditBytes(make_valid_027());
  CHECK(formatReport(safe).find("SAFE") != std::string::npos);
}

void test_file_path_api() {
  std::cout << "  - auditFile on samples written under build dir\n";
#ifdef VDEX_TEST_BUILD_DIR
  std::filesystem::path dir =
      std::filesystem::path(VDEX_TEST_BUILD_DIR) / "vdex-test-samples";
#else
  std::filesystem::path dir = std::filesystem::path("vdex-test-samples");
#endif
  dump_canonical_samples(dir);

  Report ok21 = auditFile((dir / "valid021.vdex").string());
  CHECK(ok21.safe);
  Report ok27 = auditFile((dir / "valid027.vdex").string());
  CHECK(ok27.safe);

  Report bomb = auditFile((dir / "deps_bomb021.vdex").string());
  CHECK(bomb.has(VulnCode::VerifierDepsSizeBomb));

  Report wrap = auditFile((dir / "wrap_offset027.vdex").string());
  CHECK(wrap.has(VulnCode::SectionOffsetWrap32));

  Report missing = auditFile((dir / "does-not-exist.vdex").string());
  CHECK(missing.has(VulnCode::ReadFailed));
}

void test_mutation_robustness() {
  std::cout << "  - randomized mutation / fuzz buffers never crash\n";
  std::mt19937 rng(0x56444558u);  // "VDEX"
  const std::vector<std::vector<uint8_t>> seeds = {make_valid_021(),
                                                  make_valid_027()};
  constexpr int kIterations = 4000;
  for (int iteration = 0; iteration < kIterations; ++iteration) {
    std::vector<uint8_t> buffer;
    if (iteration % 2 == 0) {
      buffer = seeds[iteration % seeds.size()];
      const int mutations = 1 + static_cast<int>(rng() % 5);
      for (int m = 0; m < mutations && !buffer.empty(); ++m) {
        const std::size_t off = rng() % buffer.size();
        const int kind = static_cast<int>(rng() % 4);
        if (kind == 0) {
          buffer[off] = static_cast<uint8_t>(rng());
        } else if (kind == 1 && off + 4 <= buffer.size()) {
          const uint32_t value = rng();
          buffer[off + 0] = static_cast<uint8_t>(value & 0xFFu);
          buffer[off + 1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
          buffer[off + 2] = static_cast<uint8_t>((value >> 16) & 0xFFu);
          buffer[off + 3] = static_cast<uint8_t>((value >> 24) & 0xFFu);
        } else if (kind == 2) {
          const std::size_t insert_count = rng() % 16;
          buffer.insert(buffer.begin() + static_cast<std::ptrdiff_t>(off),
                        insert_count, static_cast<uint8_t>(rng()));
        } else if (off < buffer.size()) {
          buffer.erase(buffer.begin() + static_cast<std::ptrdiff_t>(off));
        }
      }
    } else {
      buffer.resize(rng() % 1024);
      for (uint8_t& byte : buffer) byte = static_cast<uint8_t>(rng());
    }

    Report report;
    try {
      report = auditBytes(buffer);
    } catch (const std::exception& ex) {
      ++g_failures;
      std::cerr << "[FAIL] audit threw on mutated buffer: " << ex.what() << "\n";
      continue;
    }
    for (const Finding& finding : report.findings) {
      if (static_cast<uint32_t>(finding.code) > 99u) {
        ++g_failures;
        std::cerr << "[FAIL] invalid code " << static_cast<uint32_t>(finding.code)
                  << "\n";
      }
    }
  }

  // 极端计数构造：027 声明海量节区但文件很小（不得按计数循环/分配）。
  Buffer huge;
  huge.resize(32, 0);
  huge.patch_bytes(0, "vdex", 4);
  huge.patch_bytes(4, "027\0", 4);
  huge.patch_u32(8, 0xFFFFFFFFu);
  Report huge_report = auditBytes(huge.take());
  CHECK(!huge_report.safe);
  CHECK(huge_report.has(VulnCode::SectionTableTruncated));
}

}  // namespace

int main(int argc, char** argv) {
  if (argc >= 2 && std::string(argv[1]) == "--dump-samples") {
    const std::string dir = argc >= 3 ? argv[2] : "vdex-samples";
    dump_canonical_samples(std::filesystem::path(dir));
    std::cout << "canonical VDEX samples written to: " << dir << "\n";
    return 0;
  }

  struct TestCase {
    const char* name;
    void (*fn)();
  };
  const TestCase tests[] = {
      {"valid_021_passes", test_valid_021_passes},
      {"valid_027_passes", test_valid_027_passes},
      {"wrap_offset_detected", test_wrap_offset_detected},
      {"section_overlap_detected", test_section_overlap_detected},
      {"section_overlaps_header_detected", test_section_overlaps_header_detected},
      {"duplicate_kind_detected", test_duplicate_kind_detected},
      {"dex_slice_oob_detected", test_dex_slice_oob_detected},
      {"checksum_count_mismatch_detected", test_checksum_count_mismatch_detected},
      {"quickening_offset_attacks_detected",
       test_quickening_offset_attacks_detected},
      {"deps_bomb_detected", test_deps_bomb_detected},
      {"header_anomalies", test_header_anomalies},
      {"range_helper_and_formatting", test_range_helper_and_formatting},
      {"file_path_api", test_file_path_api},
      {"mutation_robustness", test_mutation_robustness},
  };

  std::cout << "vdex_audit unit tests (" << sizeof(tests) / sizeof(tests[0])
            << " cases)\n";
  for (const TestCase& test : tests) {
    std::cout << "[ RUN      ] " << test.name << "\n";
    test.fn();
    std::cout << "[       OK ] " << test.name << " (cumulative checks="
              << g_checks << ", failures=" << g_failures << ")\n";
  }

  std::cout << "\n"
            << (g_failures == 0 ? "ALL TESTS PASSED" : "TESTS FAILED")
            << " — checks=" << g_checks << " failures=" << g_failures << "\n";
  return g_failures == 0 ? 0 : 1;
}
