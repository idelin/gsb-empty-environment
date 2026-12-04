# PST NDB 层静态检测组件（`pst_ndb`）

企业邮件归档系统在导入外部 PST 文件之前调用的 C++17 静态安全检测组件。
组件以**纯 C++17 标准库**实现（无第三方依赖、无网络、不修改输入），对
PST 的 NDB（Node Database）存储层做 fail-closed 校验，拦截以下攻击：

- 伪造/损坏的 `!BDN` 魔数与未知 ANSI/Unicode 版本；
- 根节点 BREF 偏移非法（越界、未对齐、零 BID/IB）；
- BBT / NBT 双层 B-Tree 的循环引用、`cLevel` 不严格递减、页内键值
  非严格单调递增、跨页键区间错序；
- 物理偏移与块长度越界、页/块之间的非法重叠、块尾 BID 不一致；
- XBLOCK / XXBLOCK 间接块树的缺失 BID（零 BID / BBT 中不存在的 BID）、
  块引用环路，以及 `lcbTotal` 累加的整数回绕。

## 检测矩阵

| 攻击面 | 强制校验 | 主要问题码 |
| --- | --- | --- |
| 文件头 | `!BDN`（`21 42 44 4E`）、`SM`（`53 4D`）、`wVer=0x0017` ANSI / `0x0018` Unicode | `BadMagicBdn`、`BadClientMagicSm`、`UnsupportedVersion` |
| 根 BREF | 位于头内固定槽位；BID/IB 非零；IB 512 字节对齐；`[ib, ib+512)` 不越界 | `RootBref*` |
| BTPAGE 页尾 | `cEnt/cEntMax/cbEnt/cLevel` 位于页尾 4 字节；`cEnt <= cEntMax`；`cEnt*cbEnt <= rgEntries` 容量（ANSI 496 / Unicode 488）；`cbEnt` 不小于逻辑步长 | `PageTailInconsistent`、`PageEntryStrideInvalid`、`PageTailTruncated` |
| B-Tree 层级 | 沿每条父子边子页 `cLevel < 父页 cLevel`（严格递减）；深度/页数预算 | `LevelNotStrictlyDecreasing`、`TreeDepthLimit`、`TreePageBudget` |
| 键序 | 每页键严格递增（重复或逆序均拒绝）；子页键不得低于父分隔键 | `KeyNotStrictlyIncreasing`、`KeyRangeViolation` |
| 树引用 | 子页 BREF 的 BID 非零、IB 512 对齐且页体不越界；已访问页再次出现即环路 | `TreeCycleDetected`、`RefOffsetOutOfBounds`、`RefAlignment`、`RefZeroBid` |
| 物理布局 | 全部页/块登记到区间台账，排序扫描重叠；块范围由 `roundUp64(cb+trailer)` 自洽解析并校验块尾 BID | `PhysicalOverlap`、`BlockTrailerNotFound`、`BlockBidMismatch`、`BlockLengthInvalid` |
| BBT↔NBT | BBT 叶键必须等于 `BREF.bid`；BID 不得重复；NBT 引用的 BID 必须存在于 BBT；同一 BID 的 IB 必须一致 | `BbtLeafBidMismatch`、`DuplicateBlockBid`、`NbtBidMissingInBbt`、`CrossTreeLocationMismatch` |
| XBLOCK | 头 8 字节 `btype=0x01 / cLevel=0x01 / cEnt / lcbTotal`；BREF 数组不得超出镜像与块 `cb`；子 BID 不得为零；子块边界/对齐 | `IndirectHeaderInvalid`、`IndirectMissingBid`、`RefAlignment` |
| XXBLOCK | 同头且 `cLevel=0x02`；`rgbid` 中每个 BID 必须能在 BBT 目录解析到 XBLOCK | `IndirectMissingBid` |
| 间接环路 | 记忆化 DFS + 当前路径集合，XX→X→…→XX 等回边立即判定环路并终止 | `IndirectCycleDetected`、`IndirectDepthLimit`、`IndirectNodeBudget` |
| `lcbTotal` | 子块长度用溢出检查的 `uint64` 累加；总和必须 ≤ `0xFFFFFFFF` 且等于声明的 `lcbTotal`，否则按回绕/不一致拒绝 | `LcbTotalOverflow`、`LcbTotalMismatch` |

所有解析都基于边界检查的小端读取；畸形输入不会导致越界读或抛异常，
顶层兜底会把意外错误转换为 `InternalError` 报告。

## 目录结构

- `include/pst/ndb_validator.h` — 归档引擎使用的公共 C++17 API（`Report`、`Issue`、`IssueCode`、`Options`）。
- `src/ndb_format.hpp` — NDB 二进制契约、ANSI/Unicode `Profile`、小端读取与安全算术。
- `src/ndb_validator.cpp` — 检测引擎：头校验、BBT/NBT 遍历、块解析、间接树、重叠分析。
- `src/cli.cpp` — 命令行扫描器 `pst_ndb_check`。
- `tests/test_framework.hpp` — 零依赖迷你测试框架。
- `tests/pst_builder.hpp` — 合成合法/畸形 NDB 载荷的构造器（与引擎共用同一二进制契约）。
- `tests/test_ndb_validator.cpp` — 38 个单元/鲁棒性用例。
- `tools/gen_samples.cpp` — 生成示例 PST NDB 载荷的小工具。

## 构建与测试

要求 C++17 编译器与 CMake ≥ 3.16（已在 Apple Clang 21 / CMake 4.2 验证）。

```bash
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

测试二进制也可直接运行并支持名称过滤：

```bash
./build/pst_ndb_tests                 # 全部用例
./build/pst_ndb_tests key             # 只运行名称含 key 的用例
./build/pst_ndb_tests --list          # 列出全部用例
```

 sanitizer 验证（开发期已执行，38/38 通过且无 ASan/UBSan 报告）：

```bash
cmake -S . -B build-san \
  -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer -g -O1" \
  -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined"
cmake --build build-san -j
./build-san/pst_ndb_tests
```

> 说明：本沙箱中 `/usr/bin/ar`、`/usr/bin/clang++` 等是依赖
> xcode-select 的 shim（无 GUI 会话时会失败）。`CMakeLists.txt` 会在
> 检测到这些 shim 且真实 Command Line Tools 工具存在时自动改用
> `/Library/Developer/CommandLineTools/usr/bin` 下的真实工具；在其他
> 平台上这些逻辑为空操作。

## 命令行用法

```bash
./build/pst_ndb_check <pst-file>
```

退出码：`0` 结构合法；`1` 发现违规（报告打印每条问题的树、偏移、数值
与说明）；`2` 参数或文件访问错误。

```text
$ ./build/pst_ndb_check examples/sample_valid_xxblock.pst
PST NDB static scan report
...
BBT pages/entries: 1 / 7
NBT pages/entries: 1 / 2
Blocks resolved  : 7
Indirect nodes   : 3 (cycle findings: 0)
Result           : PASS - no NDB violations
```

## 供归档引擎调用的 API

```cpp
#include "pst/ndb_validator.h"

using namespace pst::ndb;

Options options;                 // 可选：深度/页数/节点预算、上限
options.maxTreeDepth = 64;

Report report = validateFile("/incoming/mail.pst", options);
// 或对已读入内存的镜像：
// Report report = validate(data.data(), data.size(), options);

if (!report.clean()) {
    for (const Issue& issue : report.issues) {
        // issue.code / issue.tree / issue.offset / issue.value / issue.message
        archiveEngine->quarantine(path, issueCodeName(issue.code), issue.offset);
    }
}
```

`IssueCode` 为稳定枚举（数值不再重排），`issueCodeName()` 提供短名；
`formatReport()` 生成与 CLI 一致的文本报告。需要自行累加块长的引擎
可复用 `accumulateLengths()` 与 `checkLcbTotal()`（溢出安全）。

## 二进制契约要点

组件遵循 [MS-PST] NDB 层的结构语义，并在 `src/ndb_format.hpp` 中以
单一事实源固化检测契约（测试构造器与引擎共用）：

- 头偏移：`0x00` `!BDN` u32；`0x08` `SM` u16；`0x0A` `wVer` u16
  （`0x0017` ANSI：BID/IB 为 u32、BREF 8 字节、尾 trailer 12 字节、
  页条目容量 496；`0x0018` Unicode：BID/IB 为 u64、BREF 16 字节、
  trailer 16 字节、容量 488）；根 NBT/BBT BREF 槽位于 `0x60`/`0x70`。
- BTPAGE 固定 512 字节：条目从页首按 `cbEnt` 步长紧凑排列；页尾 4 字节
  元数据顺序为 `cEnt, cEntMax, cbEnt, cLevel`，其后是页 trailer
  （trailer 偏移 `512-trailerBytes`，BID 字段在 trailer+8）。
- 块：数据后接 BLOCKTRAILER（首字段 `cb` u16，BID 在 trailer+8），
  分配跨度 `roundUp64(cb + trailerBytes)`，块起始 64 字节对齐；页 512
  字节对齐。
- XBLOCK：`btype=0x01, cLevel=0x01, cEnt(u16), lcbTotal(u32)` +
  `cEnt` 个 BREF；XXBLOCK：`cLevel=0x02` + `cEnt` 个 BID（经 BBT 解析
  到 XBLOCK）。

## 测试覆盖

`tests/test_ndb_validator.cpp` 共 38 个用例，全部通过 `ctest`：

- 合法结构：Unicode/ANSI 标准镜像、45/100 条目多级 BBT、单页根、
  XBLOCK 链、XXBLOCK→XBLOCK→数据树（Unicode 与 ANSI）。
- 头攻击：魔数/客户端魔数/未知版本/截断/根 BREF 越界、未对齐、零 BID。
- 树攻击：键逆序与重复（BBT/NBT）、`cLevel` 越级、根自环、子页越界、
  页尾计数溢出、块重叠、块引用未对齐、深度与输入上限。
- 间接攻击：XBLOCK 零 BID、XXBLOCK 悬空/零 BID、XX↔X 环路、两级
  `lcbTotal` 不一致、非法 `cLevel`、数组越界、累加回绕原语。
- 工程鲁棒性：7 类合法夹具 × 250 次随机变异/截断、3000 个随机缓冲与
  空指针输入均不得崩溃；`validateFile` 往返与缺失文件；报告 API。

生成示例载荷：

```bash
cmake --build build --target pst_ndb_gen_samples
mkdir -p examples
./build/pst_ndb_gen_samples examples
```
