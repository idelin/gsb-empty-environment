# vdi-audit — Oracle VDI v1.1 入库静态检测组件

镜像仓库在接收 Oracle VDI（VirtualBox VDI v1.1）磁盘镜像前的静态审核组件。
使用 **C++17 且仅依赖标准库**，无网络、无第三方依赖；提供可被审核服务直接
链接的 C++ API、命令行工具，以及自带的确定性单元测试。

## 检测能力

- **头部魔数与版本**：校验 64 字节 `szFileInfo` 的 Oracle VDI 魔数前缀、
  `u32Signature == 0xBEDA107F`、`u32Version == 0x00010001`（VDI 1.1）、
  `u32HeaderSize == 512` 与镜像类型。
- **磁盘几何核验**：`blockSize` / `blocksInHdd` / `diskSize` 非零；使用
  64 位 checked 乘法计算 `blocksInHdd * blockSize`，杜绝 32 位乘积回绕；
  按 `ceil(diskSize / blockSize) == blocksInHdd` 判定几何一致性（覆盖回绕
  伪造小容量与 `diskSize` 冲突）；附加块大小对齐与遗留 CHS 几何交叉校验。
- **区域重叠拦截**：检查头部区域、Block Allocation Map 区域
  `[offBlocks, offBlocks + blocksInHdd*4)` 与数据区域
  `[offData, offData + dataBytes)` 的两两相交，以及各区域是否超出 EOF。
- **BAT 越界与别名**：逐条解析 BAT，`0xFFFFFFFF` 视为空闲；物理块号超出
  声明 `blocksAllocated` 或其数据块越过文件尾 → `VDI_BAT_ENTRY_OUT_OF_BOUNDS`
  错误；多个逻辑块映射到同一物理块 → `VDI_BAT_ALIAS` 告警（给出物理块与
  全部逻辑块号）。BAT 条目数有可配置安全上限，防止巨型头部触发 GB 级分配。
- **快照依赖图**：以 `uuidCreate` 为节点，对每个镜像的 `uuidParent` 与
  `uuidLink` 建立 child → dependency 有向边；检测缺失引用、重复 UUID、
  循环引用（输出完整环路径）与超过 `maxChainDepth`（默认 16 个节点）的
  超长链；环检测为显式迭代 DFS，深度用 Kahn 拓扑最长路计算。
- **单镜像 + 多文件链**：`auditFile` / `auditBytes` 做单镜像解析；
  `auditChain` / `auditPaths` 对一组文件做差分链联合校验并合并结论。

## 目录结构

```
include/vdi_audit/vdi_audit.hpp  公共 API 与数据模型
src/vdi_audit.cpp                解析、校验、图算法实现
src/vdi_audit_cli.cpp           vdi-audit 命令行（文本 / JSON）
tests/vdi_fixture.hpp            确定性 VDI 样本构造器（测试专用）
tests/test_vdi_audit.cpp         25 个测试套件 / 128 项断言
tests/gen_samples.cpp            正常 + 恶意样本生成器
CMakeLists.txt                   CMake 构建（含 CTest）
Makefile                         无 CMake 时的直接构建备用路径
```

## 构建与测试

需要支持 C++17 的编译器（Apple clang / GCC / Clang 均可）。

```bash
# CMake（推荐）
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure

# 或直接运行测试二进制
./build/test_vdi_audit

# 备用 Makefile
make test
```

在仅安装 Command Line Tools 的 macOS 上，`/usr/bin/ar` 可能是失败的
`xcode-select` 桩；`CMakeLists.txt` 会自动改用
`/Library/Developer/CommandLineTools/usr/bin/ar`。也可用 Makefile 路径
（直接把 `src/vdi_audit.cpp` 编入各目标，不经过归档器）。

## 命令行用法

```bash
# 多个文件视为同一条差分链联合校验；退出码：0=通过/仅告警，1=用法错误，2=拒绝
./build/vdi-audit chain-base.vdi chain-snap.vdi chain-current.vdi

# 严格策略：BAT 别名等告警也按拒绝处理
./build/vdi-audit --strict warn-bat-alias.vdi

# 调整链深度上限并输出 JSON（供审核服务集成）
./build/vdi-audit --max-depth 32 --json *.vdi

# 生成一组正常/恶意样本到目录，便于手工验证
./build/vdi-sample-gen ./samples
```

JSON 报告包含总体 `verdict`、每个镜像的头部字段与 findings、链的
`nodeCount / maxDepth / cycles / findings`，finding 带稳定 `code`
（如 `VDI_BAT_ALIAS`）、`severity`、偏移与块号上下文。

## 服务端 API 示例

```cpp
#include "vdi_audit/vdi_audit.hpp"
using namespace vdi_audit;

Options options;                 // maxChainDepth=16, 严格告警关闭
options.strictWarningsAsErrors = true;

AuditResult result = auditPaths(
    {"base.vdi", "snap1.vdi", "current.vdi"}, options);

if (result.verdict == Verdict::kReject) {
    for (const auto& image : result.images)
        for (const Finding& f : image.findings)
            auditLog(f.codeId, f.severity == Severity::kError ? "block" : "warn",
                     image.path, f.message);
    for (const Finding& f : result.chain.findings)
        auditLog(f.codeId, "block", "chain", f.message);
    rejectArtifact();
}
```

单镜像场景直接调用 `auditFile(path, options)` 或 `auditBytes(buffer, name,
options)`；需要自行组装链时，对若干 `VdiImageReport` 调用 `auditChain`。

## 判定模型

- `ACCEPT`：无任何 finding。
- `WARN`：仅有 `Warning`（当前仅 BAT 别名、未知类型、块大小/CHS 异常、
  计数不一致等可疑但不必然损坏的情况）。默认策略允许入库但记录告警；
  `strictWarningsAsErrors=true` 时升级为 `REJECT`。
- `REJECT`：存在任一 `Error`（魔数/版本/几何冲突、区域重叠或截断、
  BAT 越界、链缺失引用/重复 UUID/循环/超深等），审核服务应阻断入库。

所有 `codeName()` 字符串（`VDI_*`）是稳定的机器可读契约，测试据此断言。

## 测试覆盖

`tests/test_vdi_audit.cpp` 用 `tests/vdi_fixture.hpp` 在 `$TMPDIR` 下
确定性构造镜像，覆盖：

- 正常样本：固定（static，类型 2，恒等 BAT）、动态（normal，类型 1，
  部分分配 + 1 MiB 块）、三级差分链（`uuidParent` 串联）、`uuidLink` 边链。
- 恶意样本：文件信息魔数/签名/版本/头大小损坏、文件截断、几何乘积回绕与
  `diskSize` 冲突、零几何字段、`blocksAllocated` 越界、BAT 容量上限、
  BAT↔数据区重叠、头部↔BAT 重叠、BAT/数据区超 EOF、BAT 越界块号与保留值、
  双逻辑块别名（含严格策略）、`uuidParent`+`uuidLink` 混合环、16/17/24
  节点深度边界与策略阈值、父引用缺失、`uuidCreate` 重复、全零 UUID。

测试不依赖外部框架，`ctest` 与直接运行二进制均返回非零退出码表示失败。

## 实现备注

- 文件路径模式只读取 512 字节头部与 BAT（不读取整个数据区），适配 TB 级镜像；
  所有长度/偏移运算使用 64 位并做溢出检查。
- 图算法与扫描均为迭代实现，避免超长链/超大 BAT 导致栈溢出。
- 不解析或信任数据块内容，检测面集中在头部、映射表与 UUID 图，符合
  “入库前静态闸门”的定位。
