# vmdk_audit — VMDK 稀疏镜像解析前静态安全审计库（C++17）

面向云主机镜像导入网关的可嵌入静态漏洞检测库。在将不受信任的 VMware
HostedSparseExtent（`KDMV` / `0x564D444B`）镜像挂载到计算节点之前，对
`SparseExtentHeader`、嵌入描述符、GD/RGD、GT 与 Grain 映射、多级父链执行
**解析前**审计，输出结构化报告与明确准入判定（`admit` / `review` / `reject`）。

- 纯 C++17，仅依赖语言标准库，无第三方依赖。
- 输入支持：连续二进制缓冲区 `auditBuffer(...)`、只读随机访问回调
  `auditCallback(...)` / `IImageReader`，以及可选父链镜像表
  `ParentChainTable`。
- 所有扇区→字节乘法均做 64 位溢出检查；所有表读取都以镜像可读范围为界；
  表遍历受 `maxScanEntries` 预算约束，审计器自身不会被畸形几何拖垮。
- 自带自包含单元测试（17 组、124 项断言）与确定性 fuzz 模式；合法单层
  镜像与合法双层父子链均**零误报**，六类恶意样本全部精准检出并标注类型与偏移。

## 目录结构

```
CMakeLists.txt              # 静态库 vmdk_audit + CLI + 单元测试（CTest）
build.sh                    # 一键配置/构建/运行测试（自动探测 clang/cmake/ar）
include/vmdk_audit/vmdk_audit.hpp   # 公共 API、报告模型、错误码
src/reader.cpp             # BufferReader / CallbackReader / 入口函数
src/descriptor.cpp          # 描述符文本解析、CID 解析、路径穿越检测
src/audit.cpp               # 核心审计引擎：算术、区间、GD/GT、别名、一致性、父链
src/report.cpp              # 错误码表、JSON/文本序列化、父链表查找
src/internal.hpp            # 内部Checked算术/LE 读取工具
tools/vmdk_audit_cli.cpp    # 命令行审计工具（JSON/文本，退出码 0/2/3/1）
tests/sample_builder.hpp    # 内存样本工厂：合法基线 + 全部恶意样本
tests/test_vmdk_audit.cpp   # 自包含单元测试 + --dump / --fuzz 模式
```

## 构建与验收

```bash
./build.sh                 # cmake 配置 + 构建 + 直接运行测试 + ctest

# 或手动构建
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/vmdk_tests         # 全部断言，退出码 0 表示通过
ctest --test-dir build --output-on-failure

# 导出全部内置样本到目录，并用 CLI 逐条核验
./build/vmdk_tests --dump /path/to/samples
./build/vmdk_audit_cli /path/to/samples/mal_alias.vmdk --json

# 确定性健壮性 fuzz（4000 次截断/变异/随机缓冲）
./build/vmdk_tests --fuzz
```

`build.sh` 会自动处理 macOS 上仅装 Command Line Tools 时 `/usr/bin/ar` 等
为 xcode-select shim 的问题（优先使用
`/Library/Developer/CommandLineTools/usr/bin` 下的真实工具）。

CLI 退出码：`0=admit`，`2=review`（仅警告），`3=reject`（存在 Critical），
`1=用法/IO 错误。`--json` 输出机器可读报告。

## 嵌入示例

```cpp
#include "vmdk_audit/vmdk_audit.hpp"
using namespace vmdk_audit;

// 1) 缓冲区输入（缓冲区在调用期间保持有效）
AuditOptions options;
options.maxChainDepth = 32;          // 父链安全深度上限
// options.chainTable = &chainTable; // 可选：父链镜像表

AuditReport report = auditBuffer(imageBytes.data(), imageBytes.size(), options);

if (report.verdict == Verdict::Reject) {
    for (const Issue& issue : report.issues) {
        // issue.code / issue.type / issue.offset / issue.sector /
        // issue.source / issue.detail 即为精准证据
    }
    // 网关拒绝挂载并上报 report.toJson()
} else if (report.verdict == Verdict::Review) {
    // 转人工复核
} else {
    // 准入挂载
}

// 2) 只读随机访问回调（例如文件/对象存储 range reader）
AuditReport r2 = auditCallback(
    imageSize,
    [&](uint64_t offset, void* dst, size_t n) -> bool {
        return readRange(offset, dst, n); // 越界/失败返回 false
    });

// 3) 父链镜像表：键为 parentFileNameHint，条目携带 CID 与（可选）描述符原文
ParentChainTable table;
ChainEntry parent;
parent.hint = "parent.vmdk";
parent.cid = 0x11111111;
parent.parentCid = kBaseParentCid;   // 0xFFFFFFFF = 基础盘
parent.descriptor = parentDescriptorTextBytes; // 可选，用于偏移精确的链上发现
table.entries.push_back(parent);

AuditOptions chainOptions;
chainOptions.chainTable = &table;
AuditReport child = auditBuffer(childImage, chainOptions);
```

## 头部布局（小端 SparseExtentHeader，512 字节）

| 偏移 | 长度 | 字段 | 说明 |
|---:|---:|---|---|
| 0 | 4 | `magicNumber` | 必须为 `0x564D444B`（磁盘字节 `KDMV`） |
| 4 | 4 | `version` | 接受 1..3 |
| 8 | 4 | `flags` | 标志位（仅记录） |
| 12 | 8 | `capacity` | 容量（扇区数） |
| 20 | 8 | `grainSize` | 每 Grain 扇区数，须 `>=8` 且为 2 的幂 |
| 28 | 8 | `descriptorOffset` | 嵌入描述符起始扇区 |
| 36 | 8 | `descriptorSize` | 描述符长度（扇区） |
| 44 | 4 | `numGTEsPerGT` | 每 GT 条目数（通常 512） |
| 48 | 8 | `rgdOffset` | 冗余 GD 起始扇区 |
| 56 | 8 | `gdOffset` | 主 GD 起始扇区 |
| 64 | 8 | `overHead` | 元数据总扇区数 |
| 72 | 1 | `uncleanShutdown` | |
| 73 | 1 | `singleLineEndChar` | 通常 `0x0A` |
| 77 | 2 | `compressAlgorithm` | 0=无压缩，1=zlib |

GD 每项为 u32 扇区号指向 GT；GT 每项为 u32 扇区号指向 Grain 起始扇区；
GT 条目值 `0`/`1` 按稀疏/零块哨兵处理。

## 检测不变量与验收样本对照

| 攻击类别 | 检出 Code（`type`） | 证据偏移语义 | 内置样本 / 测试 |
|---|---|---|---|
| 合法单层稀疏镜像 | 无 Issue → `admit` | — | `makeValidSingle()` / `testValidSingleZeroFalsePositive` |
| 合法双层父子链 | 无 Issue → `admit`，`chain.validatedDepth=1` | — | `makeValidChild()`+`ParentChainTable` / `testValidTwoLayerChain` |
| 偏移 `sector*512` 64 位溢出 | `OFFSET_MUL_OVERFLOW` (`VMDK/ARITH/OFFSET_MUL64_OVERFLOW`) | 头部字段偏移（`descriptorOffset`@28） | `makeOverflowOffset()` |
| `capacity*512` 溢出 | `CAPACITY_MUL_OVERFLOW` | `capacity`@12 | `makeCapacityOverflow()` |
| `grainSize*512` 溢出 | `GRAIN_SIZE_MUL_OVERFLOW`（伴 `GEOMETRY_OVERFLOW`） | `grainSize`@20 | `makeGrainByteOverflow()` |
| grainSize 非 2 幂/`<8`/0 | `GRAIN_SIZE_INVALID` | `grainSize`@20，`sector`=坏值 | `makeGrainSizeInvalid(12/6/0/...)` |
| 魔数错误 | `BAD_MAGIC` | 0 | `makeBadMagic()` |
| Grain 覆盖 GD/RGD/GT/描述符 | `GRAIN_OVERLAPS_METADATA` | 肇事 GTE 条目的镜像字节偏移（如 GT0 slot0 = 2048） | `makeOverlapDataMetadata()` |
| 元数据区间互相重叠 | `METADATA_REGION_OVERLAP` | 后声明区间的引用字段/条目偏移（如 `gdOffset`@56） | `makeMetadataOverlap()` |
| 越界表/Grain | `REGION_OUT_OF_BOUNDS` / `DESCRIPTOR_OUT_OF_RANGE` / `GT_TRUNCATED` / `GRAIN_OUT_OF_BOUNDS` / `DIRECTORY_TRUNCATED` | 引用字段或指针条目偏移 | 由畸形样本级联覆盖 |
| 多个 GT 条目别名同一物理 Grain | `GT_ENTRY_ALIAS` (`VMDK/TABLE/GT_ENTRY_ALIAS`) | **第二次**别名 GTE 偏移（样本中 2052），`detail` 含首次偏移 2048 | `makeAlias()` |
| 主 GD 与 RGD 映射不一致 | `GD_RGD_MISMATCH` | RGD 条目偏移（样本 RGD[0]=1536），`detail` 含 `primaryGD=4 redundantRGD=8` | `makeGdRgdMismatch()` |
| 父链自引用（CID==parentCID） | `CHAIN_SELF_REFERENCE` | 描述符中 `parentCID` 值的绝对偏移（样本 584） | `makeSelfLoop()` |
| 父链环路（表驱动 A↔B） | `CHAIN_CYCLE` | 回环边 `parentFileNameHint` 值偏移，`source="chain-table:cycle_b.vmdk"` | `testChainCycle` |
| 链深度超上限 | `CHAIN_TOO_DEEP` | 越限边 hint 偏移；精确小上限与默认 32 上限 40 节点链均测 | `testChainTooDeepPrecise` / `...DefaultCap` |
| `parentFileNameHint` 路径穿越 | `CHAIN_PATH_TRAVERSAL` | hint 值起始偏移（样本 `../../../../etc/passwd`@613）；覆盖 `/`、`\`、`%2e%2e` | `makePathTraversal()` / `testPathTraversal` |
| CID 错配 / 父表缺失 | `CHAIN_CID_MISMATCH`（Critical）/ `CHAIN_PARENT_MISSING`（Warning→`review`） | parentCID/hint 偏移 | `testChainCidMismatch` / `testChainParentMissingIsWarning` |
| 回调读取路径 / JSON·文本序列化 | — | — | `testCallbackReader` / `testReportSerialization` |

所有 Finding 均带稳定 `code`（枚举 + 字符串）、层级 `type`、中文 `message`、
`severity`、`offset`（证据字节偏移）、`sector`（相关扇区值）与 `detail`。
链表条目内发现的 `offset` 相对于该条目描述符缓冲区，并用 `source`
（`chain-table:<hint>`）标注出处；镜像内发现 `source="image"`。

## 判定策略

- 任一 `Critical` → `verdict=reject`、`admitted=false`（准入网关应阻断挂载）。
- 无 Critical 但有 `Warning` → `verdict=review`（人工复核）。
- 无任何 Issue → `verdict=admit`。
- 合法基线样本在测试与 CLI 下均为 `admit` 且 `issues` 为空。

## 安全实现要点

- 溢出安全：`checkedMulU64`/`checkedAddU64` 覆盖 `capacity*512`、
  `grainSize*512`、`sector*512`、`grainSize*numGTEsPerGT`、区间端点。
- 无越界读：头部按 512 字节窗口有界解码；GD/RGD/GT 读取长度取
  `min(声明条目数, 镜像可读条目数, maxScanEntries)`；`IImageReader` 严格校验区间。
- 不按不可信计数分配巨型缓冲区：分配大小始终由镜像剩余字节约束。
- 区间分析为 O(n log n) 排序扫描 + 二分窗口，避免大镜像下 O(n²)。
- 父链遍历用 visited 集合终止环，深度上限默认 32；路径穿越在原始 hint 上
  检测 `..` 段（`/` 与 `\` 分隔）及 `%2e%2e` 编码。
- 已用 Apple Clang 21（C++17，`-Wall -Wextra -Wpedantic` 零警告）、
  ASan+UBSan 构建运行 124 项断言与 4000 次确定性 fuzz，均无异常。

## 验证记录（本环境）

- `./build.sh`：构建成功；`vmdk_tests` → `checks=124 failures=0 / ALL TESTS PASSED`；
  CTest `100% tests passed`。
- `build-asan`（`-fsanitize=address,undefined`）：单测 124/124 通过；
  `--fuzz` 4000 次迭代无崩溃/无 sanitizer 报告。
- CLI 对导出样本的退出码：`valid.vmdk`/`valid_child.vmdk` → 0；
  六类恶意样本 → 3，且 JSON 中 `code`/`offset` 与上表一致。
