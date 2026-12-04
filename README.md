# hdf5_audit — HDF5 静态漏洞检测库（C++17 纯标准库）

面向 AI 模型 / 科研数据安全准入服务的 HDF5 文件静态审计组件。不依赖
libhdf5 或任何第三方库，直接按 HDF5 磁盘格式解析元数据，对攻击者构造的
对象头续块环路、畸形 B-Tree 指针、超高维分块与整数溢出分配等问题进行
有界、可复现的检测，并输出结构化结论（文本 / JSON / C ABI）。

## 检测覆盖

| 任务要求 | 实现位置 | 关键 Finding 码 |
| --- | --- | --- |
| Superblock 魔数定位（支持 0 / 用户块偏移扫描） | `locateSuperblock` / `decodeSuperblock` | `MagicNotFound`, `UserBlockDetected` |
| v0 / v2 / v3 版本与 `offsetSize` / `lengthSize` 合法性 | `decodeSuperblock` | `UnsupportedSuperblockVersion`, `InvalidOffsetSize`, `InvalidLengthSize`, `SuperblockTruncated` |
| Object Header 消息链解析（v1 8 字节消息头；v2 前缀 + 紧凑消息头自适应） | `parseOhV1` / `parseOhV2` / `extractMessages` | `ObjectHeaderTruncated`, `MessageHeaderTruncated`, `MessageDataTruncated`, `MessageChainBudgetExceeded` |
| Object Header Continuation 跟踪：偏移越界、长度非法、循环引用、深度/块数预算 | `followContinuationMessage` / `walkContinuationBlock` | `ContinuationOffsetOutOfBounds`, `ContinuationLengthInvalid`, `ContinuationCycle`, `ContinuationDepthExceeded`, `ContinuationBudgetExceeded` |
| Local Heap（`HEAP`）头/数据段边界与空闲链表指针、环路 | `validateLocalHeap` | `LocalHeapMagicInvalid`, `LocalHeapTruncated`, `LocalHeapPointerOutOfBounds`, `LocalHeapFreeListCycle` |
| v1 B-Tree（`TREE`）头、子指针/兄弟指针边界、祖先环路与兄弟链环路、深度预算 | `walkBTreeV1` / `walkSiblingChain` | `BTreeMagicInvalid`, `BTreePointerOutOfBounds`, `BTreeCycle`, `BTreeDepthExceeded`, `BTreeNodeTruncated` |
| v2 B-Tree（`BTHD`/`BTIN`/`BTLF`）节点指针图边界与环路 | `validateV2BTree` / `walkV2Node` | `V2BTreeHeaderInvalid`, `BTreePointerOutOfBounds`, `BTreeCycle` |
| Dataspace 维度乘积 64 位回绕检测、秩上限、策略元素数上限 | `parseDataspaceMessage` + `checkedMul` | `DataspaceProductOverflow`, `DataspaceRankTooLarge`, `DataspaceProductTooLarge` |
| 分块数据集逻辑块尺寸阈值（分块维乘积 × datatype 元素大小，溢出检查） | `analyzeChunkedDataset` / `parseLayoutMessage` | `ChunkDimsOverflow`, `ChunkLogicalBlockTooLarge` |
| 过滤管线解析与压缩声明比例（逻辑块 / B-Tree 块记录声明存储长度）阈值 | `parseFilterPipelineMessage` / `parseChunkLeafRecords` | `FilterPipelineTruncated`, `FilterCountTooLarge`, `UnknownFilter`, `CompressionRatioExceeded`, `CompressionRatioInvalid`, `ChunkDataOutOfBounds` |

所有遍历都带显式预算（续块深度/块数、OH 数量、B-Tree 深度/节点数、
堆空闲节点数、每流消息数、Finding 上限），所有地址/长度运算先做边界
检查与溢出检查；库不会依据攻击者提供的尺寸进行无界分配。

## 目录结构

```
include/hdf5_audit/hdf5_audit.hpp     # C++17 公共 API（Config / AuditReport / audit*）
include/hdf5_audit/hdf5_audit_c.h     # 稳定 C ABI（供 Python/Go/Java 等 FFI 调用）
src/hdf5_audit.cpp                    # 解析与检测引擎（单实现 TU，纯标准库）
src/hdf5_audit_c.cpp                 # C ABI 实现（JSON 报告）
src/hdf5_audit_cli.cpp               # 命令行扫描器 hdf5_audit_cli
tests/hdf5_fixture.hpp               # 二进制夹具构造 DSL + 正常/恶意样本生成器
tests/test_hdf5_audit.cpp            # 36 个测试用例 / 107 项断言 + --dump-fixtures
tests/fuzz_driver.cpp                # 随机/变异模糊驱动（可选目标 hdf5_audit_fuzz）
CMakeLists.txt                       # 静态库、CLI、测试、CTest
```

## 构建与测试

需要 C++17 编译器（clang++ / g++）与 CMake ≥ 3.16，无网络与第三方依赖。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

CTest 包含：单元测试、导出 32 个构造夹具、CLI 对正常文件放行（退出码 0）
与对续块环路/无魔数恶意文件拒绝（退出码 2）的端到端用例。

也可以直接运行测试二进制查看明细：

```bash
./build/hdf5_audit_tests
# 把全部正常/恶意夹具导出到目录（供手动用 CLI 或其他解析器对照）
./build/hdf5_audit_tests --dump-fixtures build/fixtures
./build/hdf5_audit_cli --json build/fixtures/normal_classic.h5
./build/hdf5_audit_cli build/fixtures/cont_cycle_ab.h5 ; echo $?   # 2
```

macOS 沙箱备注：若 `/usr/bin/ar` 是失效的 xcode 垫片（`xcode-select`
无活动开发者目录），CMake 会优先使用
`/Library/Developer/CommandLineTools/usr/bin/ar`；也可将真实 CLT
`ar`/`ranlib` 所在目录加入 `PATH`。

## 供准入服务调用

C++ 示例：

```cpp
#include <hdf5_audit/hdf5_audit.hpp>
hdf5audit::Config cfg;                 // 所有阈值均有安全默认值
cfg.maxChunkLogicalBytes = 256ull << 20;
cfg.maxCompressionRatio = 10000.0;
hdf5audit::AuditReport report = hdf5audit::auditFile(path, cfg);
if (!report.accepted) {
    // report.findings: code / severity / offset / context / message
    // report.toJson() 可直接写入准入日志或消息队列
    reject(path, report.toJson());
}
```

内存图像入口：`auditBuffer(const uint8_t*, size_t, Config)` 与
`auditBytes(const std::vector<uint8_t>&, Config)`；文件入口 `auditFile`
最多读取 `Config::maxFileBytes`（默认 2 GiB），I/O 错误以 `IoError`
Finding 返回而不是抛异常。

跨语言 C ABI：

```c
#include "hdf5_audit/hdf5_audit_c.h"
char* json = hdf5_audit_scan_file("/data/incoming/model.h5");
int accepted = hdf5_audit_accepted_file("/data/incoming/model.h5");
/* ... 使用 json ... */
hdf5_audit_free(json);
```

CLI 退出码：`0` 放行（无 Error/Critical），`2` 拒绝（含畸形/恶意与
I/O 错误），`1` 用法错误。支持 `--json` 与
`--max-chunk-bytes`、`--max-ratio`、`--max-cont-depth`、
`--max-dataspace-rank`、`--max-file-bytes`（选项可置于文件前后，亦支持
`--opt=value` 形式）。

## 测试样本策略

测试不依赖 libhdf5：`tests/hdf5_fixture.hpp` 用小的二进制构造器按规范
布局生成一个完整的经典层次（v0 Superblock → 根 OH/STAB → Local Heap +
v1 组 B-Tree 叶节点 → 数据集 OH（Dataspace/Datatype/Filter Pipeline/
Layout v3）→ 分块 v1 B-Tree → chunk 记录与载荷 → 子组），以及 27 个
定向恶意样本（魔数缺失/错位、版本与尺寸非法、续块越界与 A↔B/自环/
深链、Heap 魔数/空闲链环/越界、v1 子指针越界/祖先环/兄弟环、v2 B-Tree
环/野指针、维度乘积回绕/秩超大、逻辑块超大/分块维溢出、压缩比超限/
零存储、过滤管线截断/数量超限、消息头/数据截断、v2 Superblock/OH 等）。

验证状态：Release 与 `-Wall -Wextra -Wpedantic -Wshadow -Wconversion`
构建均无警告；36 个用例 / 107 项断言全部通过；CTest 5/5 通过；
ASan+UBSan 下全套测试以及累计 3 万余次随机/变异模糊审计无内存错误、
无未定义行为、无卡死；32 个导出夹具的 CLI JSON 报告均可被标准 JSON
解析器解析。

## 边界与说明

- 本库是**静态元数据审计器**：不解压数据、不实例化 HDF5 对象，因此
  不会被压缩炸弹直接耗尽内存；压缩比例检查基于 chunk B-Tree 记录中
  声明的存储长度与逻辑块尺寸。
- v2 Object Header 的消息头编码按规范紧凑格式（type u8 / size u16 /
  flags u8）实现，并对经典 8 字节头与其它候选做自适应校验；Superblock
  v2/v3 的 checksum 字段被解析但不强制校验（校验失败本身不构成此次
  威胁模型中的拒绝条件）。
- 阈值为准入策略默认值，应按业务的模型/科研数据规模通过 `Config` 调整；
  所有 Finding 码为稳定 ABI，新增码只追加不复用。
