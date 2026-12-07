# pef_security — Apple PEF 静态漏洞检测库（C++17）

面向经典 PowerPC（`'pwpc'`）CFM 宿主在装载第三方 Apple PEF
（Preferred Executable Format，`Joy!` / `peff`，formatVersion=1）可执行容器前的
静态安全核查库。**纯 C++17 标准库实现，无任何第三方依赖、不执行镜像中的代码或字节码**，
直接对原始大端序字节流完成结构解析、PIData 展开安全分析与 Loader 重定位字节码抽象解释。

格式布局严格对照 macOS SDK 自带的权威头文件
`CarbonCore/PEFBinaryFormat.h`（PEF version 1）：

- 40 字节 `PEFContainerHeader`：`tag1="Joy!"`(0x4A6F7921)、`tag2="peff"`(0x70656666)、
  `architecture` FourCC（`pwpc`/`m68k`）、`formatVersion` 为 **u32=1**（偏移 12）、
  `sectionCount`(u16@32)、`instSectionCount`(u16@34)、`reservedA`(u32@36)。
- 28 字节 `PEFSectionHeader` 数组（`#pragma pack(2)`）：
  `nameOffset`(s32@0)、`defaultAddress`(u32@4)、`totalLength/totalSize`(@8)、
  `unpackedLength/unpackedSize`(@12)、`containerLength/packedSize`(@16)、
  `containerOffset`(@20)、`sectionKind`(@24)、`shareKind`(@25)、`alignment`(log2,@26)、
  `reservedA`(@27)。sectionKind：0 Code、1 UnpackedData、2 PIData(PackedData)、
  3 Constant、4 Loader、5 Debug、6 ExecData、7 Exception、8 Traceback。
- PIData（kind=2）字节码：3 bit 操作码 + 5 bit 计数；计数为 0 时跟随 7-bit 大端
  变长计数（高位续位）。操作码 0 Zero、1 blockCopy、2 repeatedBlock（重复次数存储值=实际-1）、
  3 interleaveRepeatBlockWithBlockCopy、4 interleaveRepeatBlockWithZero。
- Loader 节：56 字节 `PEFLoaderInfoHeader`；随后 24 字节导入库表、4 字节导入符号表
  （`class<<24 | nameOffset24`）、12 字节 `PEFLoaderRelocationHeader`
  （`sectionIndex` u16、`reserved` u16、`relocCount`=16-bit chunk 数 u32、
  `firstRelocOffset`=相对重定位区起始的字节偏移 u32），以及 16 位大端重定位 chunk 流
  （高 7 bit 经 128 项掩码分发表解码，含 `RelocLgRepeat`(0x58)、`RelocSmRepeat`(0x48)、
  `RelocSmByImport`(0x30)、`RelocLgByImport`(0x52)、`RelocSmSetSectC/D`(0x31/0x32)、
  `RelocSmBySection`(0x33)、`RelocLgSetOrBySection`(0x5A) 等）。

## 目录结构

```
include/pef_security/pef.hpp   公共 API：Alert / ScanResult / scanPeF / expandPidata
src/pef_detail.hpp               大端有界 Reader、格式常量、告警工具
src/pef_scan.cpp                 容器头/节头/Loader 表解析与全部结构类核查、JSON/报告
src/pef_pidata.cpp               PIData 有界展开器（炸弹与写穿边界检测）
src/pef_reloc.cpp                重定位字节码燃料受限抽象解释 VM
tools/pefcheck.cpp               命令行扫描器（文本 / --json，退出码 0/1/2）
tests/pef_fixture.hpp            内存 PEF 镜像构建器 + PIData/重定位指令编码器
tests/test_pef.cpp               自包含单元测试（20 个用例 / 79 项检查）
CMakeLists.txt                   静态库 pef_security + pefcheck + pef_tests + CTest
```

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_CXX_COMPILER=clang++
cmake --build build -j
ctest --test-dir build --output-on-failure
# 或直接运行测试二进制：
./build/pef_tests
```

仅需 C++17 编译器与 CMake ≥ 3.16；不依赖 Catch2 等外部测试框架。
在本仓库的精简 macOS 工具链中，`CMakeLists.txt` 会在 `project()` 前自动选用
`/Library/Developer/CommandLineTools/usr/bin/ar`，规避 `/usr/bin/ar` xcode-shim
无法解析开发者目录的问题；用户显式传入 `-DCMAKE_AR` 时优先使用用户值。

## 库用法

```cpp
#include "pef_security/pef.hpp"
std::vector<std::uint8_t> bytes = /* 原始 PEF 文件字节 */;
pef::ScanOptions options;                 // 可调炸弹/重定位燃料上限
pef::ScanResult result = pef::scanPeF(bytes, options);

for (const pef::Alert& a : result.alerts) {
    // a.code 结构化枚举；a.severity；a.message；a.sectionIndex；
    // a.offset（容器内绝对字节偏移）；a.detail（越界值/索引/长度）
}
if (!result.safeToLoad()) { /* 拒绝装载 */ }
std::cout << result.report();             // 人类可读报告
std::string json = result.toJson();       // 结构化 JSON
```

也可直接调用 `pef::expandPidata()` 对单条 PIData 流做有界展开并拿到解压字节与告警。

## 命令行

```sh
./build/pefcheck [--json] [--strict-arch] \
    [--max-pidata <bytes>] [--max-reloc-actions <n>] <container.pef> [...]
./build/pefcheck - < input.pef            # 从标准输入读取
```

退出码：`0` 无 Error/Critical；`1` 发现拒绝级告警；`2` 用法/IO 错误。

## 检出规则与告警码

| 攻击/畸形类别 | 告警码（`pef::AlertCode`） | 判定要点 |
| --- | --- | --- |
| 头部截断/魔数错误/版本/架构 | `TruncatedContainerHeader`、`BadMagicTag1/2`、`UnsupportedFormatVersion`、`UnsupportedArchitecture`、`SectionTableTruncated`、`InstantiatedCountExceedsTotal` | 40/28 字节严格定长解析，大端读取全部有界 |
| offset+packedSize 溢出/越界 | `SectionRangeIntegerOverflow`、`SectionRangeOutOfFile`、`SectionDataOverlapsMetadata` | u64 求和并检测 u32 回绕与文件边界 |
| 节区间相互重叠 | `SectionOverlap` | 全部实体节 `[offset, offset+packedSize)` 两两相交判定，给出重叠长度 |
| 尺寸不变量 | `PackedSizeExceedsUnpacked`、`UnpackedSizeExceedsTotal` | 强制 packed ≤ unpacked ≤ total |
| W^X 权限违例 | `WritableExecutableSection`、`SectionShareContradiction` | ExecData(6) 恒为 RWX；Code(0) 带可写 shareKind(1/4) 亦命中；只读节带可写共享标记告警 |
| PIData 解压炸弹/写穿 | `PidataOutputExceedsUnpacked`、`PidataBombDetected`、`PidataTruncated*`、`PidataCountOverflow`、`PidataUnknownOpcode` | 逐指令算术预估展开量，双重上限（`unpackedSize` 与 `maxPidataExpansion`），RepeatedBlock/InterleaveRepeatBlock 全覆盖，不预分配巨型缓冲 |
| Loader 表越界 | `LoaderHeaderTruncated`、`ImportLibrary/ Symbol/ RelocHeaderTableOutOfBounds`、`ImportLibrarySymbolRange`、`RelocAreaOffsetOutOfBounds`、`RelocHeaderSectionOutOfRange`、`RelocStreamOutOfBounds` | 表项偏移/计数全部 u64 溢出检查与 Loader 节切片边界校验 |
| 重定位字节码畸形 | `RelocUnknownOpcode`、`RelocTruncatedInstruction`、`RelocRepeatBlockUnderflow`、`RelocNestedRepeat`、`RelocRepeatBudgetExhausted`（重复计数耗尽/燃料耗尽）、`RelocSectionIndexOutOfRange`、`RelocImportIndexOutOfRange`、`RelocWriteOutOfSection`、`RelocCursorOutOfSection` | 游标抽象解释；SetSection/BySection 索引 `< sectionCount`；ByImport 索引 `< totalImportedSymbolCount`；每次 4 字节写校验 `cursor+4 ≤ totalSize`；Repeat 重放 preceding chunk 块并由 decode-step/write-action 双燃料封顶 |

所有分析均为线性有界：恶意 `RelocLgRepeat`（计数可达 4,194,303）或巨型 PIData 计数只会触发
预算/边界告警并立即终止该流，不会导致分析器自身 OOM 或死循环。

## 单元测试覆盖（`tests/test_pef.cpp`）

- 正向对照 `valid_image_is_clean`：完整合法镜像（Code/UnpackedData/PIData/Constant/Loader
  + 导入库/符号 + SmRepeat/LgRepeat 流）零告警，并校验 VM 写动作/重放计数。
- **节区重叠**：`section_overlap_detected`（精确断言 `SectionOverlap` 与重叠长度 56/24）、
  `section_range_overflow_and_oob`、`size_invariant_violations`。
- **PIData 越界展开**：`pidata_expansion_byte_exact`（五种操作码解压字节逐字节比对）、
  `pidata_write_past_unpacked_boundary`、`pidata_interleave_out_of_bounds`、
  `pidata_decompression_bomb`、`pidata_truncated_and_unknown`。
- **畸形重定位字节码拦截**：`reloc_unknown_opcode_blocked`、
  `reloc_section_index_out_of_range`（9-bit 与 22-bit 索引）、
  `reloc_import_index_out_of_range`、`reloc_write_offset_beyond_section`、
  `reloc_lgrepeat_budget_exhaustion`（最大重复计数 + 小燃料）、
  `reloc_repeat_block_underflow`、`reloc_header_section_out_of_range`、
  `reloc_truncated_multichunk_instruction`、`reloc_nested_repeat_rejected`。
- 另含 W^X 权限、魔数/版本/架构等头部校验与 JSON/报告冒烟。

测试同时在 `-fsanitize=address,undefined` 构建下通过（0 报告）。
