# AdvFS 原始字节流静态漏洞检测库（C++17）

面向大型机 / 高可靠存储取证宿主的 Tru64 AdvFS 遗留卷镜像**挂载前**静态检测库。
纯 C++17 标准库实现，无任何第三方依赖；按小端序解析 8 KiB 页粒度的 RBMT / BMT
Mcell 元数据与带 XOR 校验字的 SBM 存储空间位图，对恶意构造的畸形镜像输出
**结构化漏洞清单**（稳定错误码 + 定位信息 + 证据字段 + JSON），并附带 200 项断言、
14 组单元测试与 4 个 CTest 端到端用例。

## 检测能力与错误码

| 取证规则 | `FindingCode`（JSON `code`） | 严重级 | 单元测试 |
| --- | --- | --- | --- |
| SBM 页 XOR 校验字不符 | `SBM_XOR_MISMATCH` | Critical | `test_sbm_xor_failure` / kitchen-sink |
| `nextMCId` 目标页 ≥ BMT/RBMT 总页数或槽位 ≥ 28 | `MCID_OUT_OF_RANGE` | Critical | `test_mcid_out_of_range` |
| `nextMCId` 指向 Mcell 自身 | `MCID_SELF_REFERENCE` | Error | `test_mcell_self_reference` |
| Mcell 链形成自指闭环 / 多节点环 | `MCELL_CHAIN_CYCLE` | Critical | `test_mcell_chain_cycle`（ mandated ① 成环） |
| `bsMRT bCnt == 0` | `BSMRT_LEN_ZERO` | Error | `test_bsmrt_length_faults` |
| `bCnt` 未按 4 字节对齐 | `BSMRT_LEN_UNALIGNED` | Error | `test_bsmrt_length_faults` |
| 记录越出单个 Mcell 256 字节载荷末尾 | `BSMRT_RECORD_OVERRUN` | Critical | `test_bsmrt_length_faults`（ mandated ② 越界） |
| 记录头 / 定长载荷截断、`bCnt<8` | `BSMRT_RECORD_TRUNCATED` | Error | 构造路径覆盖 |
| 主/扩展/影子区段逻辑页序号非严格递增 | `BSR_LOGICAL_PAGE_NOT_MONOTONIC` | Error | `test_logical_page_monotonicity` |
| `vdBlk + blockLen` 发生 uint64 回绕 | `EXTENT_PHYSICAL_WRAP` | Critical | `test_physical_range_wraps_and_bounds` |
| 物理区段越出卷边界 `[0, volumeBlocks)` | `EXTENT_OUT_OF_VOLUME` | Error | `test_physical_range_wraps_and_bounds` |
| 活跃位文件占用块在 SBM 中标记为空闲 | `SBM_BLOCK_FREE_BUT_REFERENCED` | Critical | `test_sbm_block_contradiction`（ mandated ③ SBM 矛盾） |
| 同一物理块被两个不同位文件交叉引用（块别名） | `BLOCK_ALIAS` | Critical | `test_block_alias`（ mandated ④ 别名） |
| 镜像过短 / magic / 页大小 / 表页截断 / 文件不可读 | `IMAGE_TOO_SHORT` `BAD_MAGIC` `BAD_PAGE_SIZE` `TABLE_PAGES_TRUNCATED` `READ_FAILED` | Critical | `test_truncated_and_missing_inputs` |

所有发现按 `表(RBMT/BMT/SBM) → 页 → 槽位 → 记录序号 → 错误码` 稳定排序；
每条 `Finding` 都带 `SourceLocation`（表、表内页、槽位、MCId、记录序号/类型、相关块）
与 `details` 证据键值（如 `stored_xor/computed_xor`、`cycle_mcids`、
`free_block/free_blocks`、`owner_a/owner_b/alias_start/alias_end`）。

## 二进制契约（小端，8 KiB 页）

库同时支持两种入口：完整容器镜像（页 0 为 128 字节卷头）与原始表字节流
（`scanTables(rbmt, bmt, sbm, volumeBlocks)`）。测试镜像构建器
（`tests/advfs_image_builder.hpp`）与库共用 `include/advfs/advfs.hpp` 中的布局常量，
保证契约唯一、可复现。

- **卷头（页 0，128B）**：`char[8]="ADVFSGS1"`、`version=1`、`pageSize=8192`、
  `blockSize`（`vdBlk` 单位，默认 512）、`volumeBlocks`（卷边界）、
  RBMT/BMT/SBM 页数与各自绝对起始页。
- **RBMT/BMT 页（8192B）**：128B 页头 + **28 个 Mcell 槽 × 288B**
  （32B Mcell 头 + 256B `bsMRT` 载荷；`128 + 28×288 = 8192`，编译期 `static_assert` 校验）。
  Mcell 头：`nextMCId@0 u32`、`tag@4 u32`（0=空槽，非 0=已分配）、`flags@8`、
  `bsmrtBytes@12`。`MCId = (page<<16)|slot`，`0xFFFFFFFF` 为链尾。
- **bsMRT 记录数组**：每条记录 `u32 bCnt`（含 8B 记录头的总长度）+ `u32 bType`，
  其后为类型相关载荷；`bCnt` 必须非零、4 对齐且 `offset+bCnt ≤ 256`。
  - `BSR_ATTR(1)`：`u64 bfId`、`u32 flags`（bit0=active）、`u32 fileType`、`u64 size`（`bCnt=32`）。
  - `BSR_XTNTS(2)` / `BSR_XTRA_XTNTS(3)` / `BSR_SHADOW_XTNTS(4)`：
    `u32 entryCount, u32 flags` + 每表项 24B：`u64 logicalPage, u64 vdBlk, u32 blockLen, u32 flags`。
- **SBM 页（8192B）**：32B 头（`magic='SBM1'`、`pageIndex`、`bitCount`、
  `bitmapBytes`、`xorCheck@16`）+ 4096B 位图（每物理块 1 bit，1=已分配；
  每页覆盖 32768 块）。`xorCheck` 为位图区 1024 个小端 u32 字的逐字 XOR。

检测引擎对 Mcell 链采用迭代式功能图遍历（三色状态 + 路径回溯）识别自指与闭环，
对区段先做 uint64 安全加法判定回绕/越界，再以区间/位图字扫描完成
SBM 空闲矛盾与跨文件块别名分析（避免对超大 `blockLen` 逐块迭代）。

## 构建与测试

要求 CMake ≥ 3.16 与支持 C++17 的编译器（Apple Clang / GCC / Clang）。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
```

产物：
- `build/libadvfs.a` —— 静态检测库（PUBLIC 头目录 `include/`）。
- `build/advfs_tests` —— 零依赖单元测试运行器（直接运行亦可，退出码非 0 表示失败）。
- `build/advfs_scan` —— 取证 CLI（默认输出结构化 JSON）。
- `build/advfs_mkfixture` —— 生成各类良性/恶意场景镜像（供 CTest 与手工复现）。

macOS 最小 Command Line Tools 沙箱中 `/usr/bin/ar`、`/usr/bin/ranlib` 是会报
xcode-select 错误的启动 shim；`CMakeLists.txt` 会在检测到
`/Library/Developer/CommandLineTools/usr/bin/ar` 时优先使用真实归档器，不影响
库本身的纯标准库属性。

## 作为库嵌入

```cpp
#include <advfs/advfs.hpp>

advfs::ScanOptions options;
advfs::ScanResult result = advfs::scanFile("/evidence/volume.img", options);
// 或 advfs::scanBytes(image_bytes) / advfs::scanView(ptr, len)
// 或对原始表流：advfs::scanTables(rbmt, bmt, sbm, volumeBlocks)

if (result.has(advfs::FindingCode::BlockAlias)) { /* 处置 */ }
for (const advfs::Finding& f : result.findings) {
    // f.code_name / f.severity / f.message / f.location / f.details
}
std::string json = result.toJson(2);   // 结构化漏洞清单
std::string text = result.toText();    // 人工可读报告
```

## CLI 用法

```bash
advfs_scan volume.img --json                      # 输出结构化 JSON（默认）
advfs_scan volume.img --text                     # 人工报告
advfs_scan bad.img --require-code MCELL_CHAIN_CYCLE \
                   --require-code BSMRT_RECORD_OVERRUN \
                   --require-code SBM_BLOCK_FREE_BUT_REFERENCED \
                   --require-code BLOCK_ALIAS      # 自动化验收
advfs_scan good.img --expect-clean                # 有任何发现则退出码 2
advfs_mkfixture bad bad.img                       # 生成“全漏洞”厨房镜像
advfs_mkfixture alias alias.img                   # 生成块别名场景
```

退出码：`0` 扫描完成且验收条件通过；`1` 用法/读文件/容器致命错误；`2` 缺少
`--require-code`、出现 `--forbid-code` 或 `--expect-clean` 不满足。

## 仓库结构

```
include/advfs/advfs.hpp        # 公共 API、布局常量、小端编解码、结果模型
src/advfs_scanner.cpp          # 解析 + 链环/记录/区段/SBM/别名检测引擎
src/advfs_json.cpp             # JSON 与文本报告序列化
tools/advfs_scan.cpp           # 命令行前端
tests/advfs_image_builder.hpp  # 确定性镜像构建器 + 15 个场景
tests/test_advfs.cpp           # 单元测试（200 项断言 / 14 组）
tests/mkfixture.cpp            # 场景镜像生成器
CMakeLists.txt                 # advfs 静态库 + 三个可执行目标 + CTest
```

## 测试场景映射

四个任务硬性要求的拦截均有独立、确定性的单测与 CTest 端到端验证：
- Mcell 成环：`buildCycleImage()`（p0s0↔p0s1）→ `test_mcell_chain_cycle`。
- bsMRT 越界：`buildBsmrtFaultImage()`（`bCnt=0/7/240@offset32/300`）→
  `test_bsmrt_length_faults`。
- SBM 矛盾：`buildSbmContradictionImage()`（bf=2001 占用 500..503 而位图为 0）→
  `test_sbm_block_contradiction`；XOR 失败另见 `buildSbmXorImage()`。
- 块别名：`buildBlockAliasImage()`（bf=3001 [700,704) 与 bf=3002 [702,704)）→
  `test_block_alias`。

`bad`（kitchen-sink）镜像在单个文件内注入全部 12 类漏洞，供
`cli_bad_headline_codes` CTest 与 `test_kitchen_sink_reports_every_class_and_json`
做全链路回归。
