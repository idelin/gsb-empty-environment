// SPDX-License-Identifier: Apache-2.0
//
// vdex_audit —— 可嵌入的 VDEX（Verifier Dependencies & Dex Container）
// 静态漏洞检测库（C++17，仅依赖标准库）。
//
// 本库只做**离线、只读、有界**的结构校验，不解析/执行 DEX 字节码，
// 也不调用任何外部工具。所有长度/偏移均先做 64 位无符号运算与边界检查，
// 畸形输入只会产生结构化 Finding，不会导致越界读、整数回绕或按声明计数
// 无界分配。
//
// 支持的容器布局（小端）：
//   * 魔数 4 字节 "vdex"，随后 4 字节版本标签（真实文件为 ASCII "021\0"
//     /"027\0"；同时容忍无 NUL 的 "021"/"027" 以及小端 u32 数值 21/27）。
//   * 021 布局：32 字节定长头
//       [0..4)   magic "vdex"
//       [4..8)   version
//       [8..12)  dex_section_version（4 字节 ASCII 标签，如 "002\0"）
//       [12..16) number_of_dex_files   (u32)
//       [16..20) verifier_deps_size    (u32)
//       [20..24) DexSectionHeader.dex_size
//       [24..28) DexSectionHeader.dex_shared_data_size
//       [28..32) DexSectionHeader.quickening_info_size
//     其后按顺序为：N 个 u32 校验和数组、DEX 映像块（dex_size，内含 N 个
//     拼接 DEX，每个 DEX 头 0x20 处为 file_size）、shared data 块、
//     Quickening 块（N 个 u32 偏移表 + 记录载荷）、Verifier Deps 块。
//   * 027 布局：12 字节定长头（magic/version/number_of_sections），
//     紧随 number_of_sections 个 12 字节 VdexSectionHeader
//     { u32 section_kind; u32 section_offset; u32 section_size; }。
//     kind: 0=kChecksumSection, 1=kDexFileSection,
//           2=kVerifierDepsSection, 3=kTypeLookupTableSection。
//     kDexFileSection 内部按顺序拼接 N 个内嵌 DEX（N 由 checksum 节的
//     u32 数组元素数决定），其后为 Quickening 偏移表与载荷。
//
// 出错偏移约定：Finding::offset 指向文件中**最直接相关的字段或结构起点**
// （例如节区表项的 section_offset 字段、DEX 头 file_size 字段、Quickening
// 表项或头部声明字段），均为 0 基字节偏移；无法定位时为 0 或 EOF。

#ifndef VDEX_AUDIT_VDEX_AUDIT_HPP
#define VDEX_AUDIT_VDEX_AUDIT_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace vdex_audit {

// 库版本（语义化版本的整数编码）。
constexpr uint32_t kLibraryVersion = 10000u;  // 1.0.0

// 识别出的 VDEX 版本布局。
enum class VersionTag : uint32_t {
  Unknown = 0,
  V021 = 21,
  V027 = 27,
};

// 结构化漏洞码。数值稳定，可直接作为宿主侧的机器可读错误码；
// 名称见 vulnCodeName()，人类可读描述见 vulnCodeDescription()。
enum class VulnCode : uint32_t {
  Safe = 0,

  // —— 容器头 / 魔数 / 版本 ——
  FileTooShort = 1,              // 文件短于读取魔数所需的 4 字节
  BadMagic = 2,                  // 魔数不是 "vdex"
  UnsupportedVersion = 3,        // 版本标签不是受支持的 021/027
  HeaderTruncated = 4,           // 定长头字段或计数所在字节超出 EOF
  SectionTableTruncated = 5,     // 节区表数组声明长度超出文件
  InvalidSectionKind = 7,        // section_kind 不在 0..3 已知集合
  DeclaredRangeOutOfBounds = 8,  // 021 链式声明块（dex/shared/q/deps）超出文件

  // —— 节区表不变量（攻击模型 2）——
  SectionOffsetWrap32 = 10,      // offset+size 的 u32 加法回绕
  SectionOutOfBounds = 11,       // 节区 [offset, offset+size) 超出文件
  SectionOverlap = 12,           // 两个节区区间互相重叠
  SectionOverlapsHeader = 13,    // 节区与头部/节区表区域重叠
  DuplicateSectionKind = 14,     // 单值 section_kind 被重复声明

  // —— 校验和 / DEX 切片不变量（攻击模型 3）——
  ChecksumArraySizeMismatch = 20, // 校验和数组元素数与 DEX 数不一致/长度非 4 倍数
  ChecksumArrayOutOfBounds = 21,  // 021 校验和数组（4*N）超出文件
  DexHeaderTruncated = 22,        // 内嵌 DEX 的 112 字节头无法完整读取
  DexBadMagic = 23,               // 内嵌 DEX 魔数不是 "dex\n"
  DexFileSizeInvalid = 24,        // DEX 头 file_size 小于最小头长度
  DexSliceOutOfSection = 25,      // DEX file_size 之和/单切片越出 DEX 节边界
  DexSliceOverlap = 26,           // 相邻 DEX 切片区间重叠

  // —— Quickening / Verifier Deps（攻击模型 4）——
  QuickeningTableTruncated = 30,  // Quickening 偏移表本身超出所属块
  QuickeningOffsetNegative = 31,  // 表项按 int32 解释为负（最高位置位）
  QuickeningOffsetOutOfBounds = 32, // Quickening 偏移指向块外
  VerifierDepsSizeBomb = 40,      // verifier_deps_size 远超剩余字节（预分配炸弹）
  VerifierDepsOutOfBounds = 41,   // Verifier Deps 声明区间超出文件

  // —— 宿主 / IO ——
  ReadFailed = 90,               // 文件无法打开或读取
  InternalError = 99,            // 库内部异常（不应发生）
};

// 单条结构化发现。
struct Finding {
  VulnCode code = VulnCode::Safe;
  uint64_t offset = 0;   // 出错字段/结构的 0 基文件偏移
  uint64_t value = 0;    // 相关数值（如声明的 size / 表项原始值）
  uint64_t length = 0;   // 相关区间长度或剩余字节数
  std::string detail;    // 人类可读上下文（含节区索引、区间等）
};

// 审计选项。默认值面向“严格检出”，且所有计数驱动的分配都有文件大小上界。
struct Options {
  // 若非 0，声明的 verifier_deps_size 超过该绝对字节数也判定为预分配炸弹。
  // 默认 0 表示只按“声明大小 > 数据起点到 EOF 的剩余字节”判定。
  uint64_t max_declared_verifier_deps = 0;

  // 是否校验内嵌 DEX 的 8 字节魔数（畸形样本通常会被命中）。
  bool check_embedded_dex_magic = true;

  // 是否对 027 节区执行头部/表区域重叠检查。
  bool check_section_header_overlap = true;
};

// 审计报告。safe==true 表示未发现任何漏洞不变量被破坏，可交下游解析。
struct Report {
  bool safe = false;
  VersionTag version = VersionTag::Unknown;
  uint32_t version_raw = 0;       // 解码出的版本号（21/27）；无法解码时为原始 u32
  uint64_t file_size = 0;
  uint32_t number_of_dex_files = 0; // 021 头部字段；027 由 checksum 数组推导
  uint32_t number_of_sections = 0;  // 仅 027
  uint32_t verifier_deps_size = 0;  // 仅 021 头部字段
  std::vector<Finding> findings;

  // 是否存在指定码的发现。
  bool has(VulnCode code) const;
  // 指定码的发现条数。
  std::size_t count(VulnCode code) const;
  // 第一条指定码的发现（无则 nullptr）。
  const Finding* first(VulnCode code) const;
};

// 审计内存缓冲区。data 可为 nullptr 且 size 为 0（会得到 FileTooShort）。
Report audit(const uint8_t* data, std::size_t size, const Options& options = {});

// 审计字节向量（等价于 audit(bytes.data(), bytes.size(), options)）。
Report auditBytes(const std::vector<uint8_t>& bytes, const Options& options = {});

// 读取并审计文件；读取失败返回含 ReadFailed 的报告（不抛异常）。
Report auditFile(const std::string& path, const Options& options = {});

// 漏洞码的稳定短名（如 "SectionOffsetWrap32"）。
const char* vulnCodeName(VulnCode code);

// 漏洞码的中文人类可读描述。
const char* vulnCodeDescription(VulnCode code);

// 格式化单条发现为单行结构化文本：
//   [VDEX-<numeric> <Name>] offset=<dec>(0x<hex>) value=<...> : <detail>
std::string formatFinding(const Finding& finding);

// 格式化整份报告（头部摘要 + 逐条发现）。
std::string formatReport(const Report& report);

// 半开区间 [a_off, a_off+a_len) 与 [b_off, b_off+b_len) 是否严格重叠。
// 相邻（首尾相接）不算重叠；所有运算使用 64 位无符号，无回绕。
bool rangesOverlap(uint64_t a_offset, uint64_t a_length,
                   uint64_t b_offset, uint64_t b_length);

}  // namespace vdex_audit

#endif  // VDEX_AUDIT_VDEX_AUDIT_HPP
