云安全取证沙箱与虚拟磁盘准入引擎在分析外部 Windows VHDX（`vhdxfile`）镜像前，需阻断针对解析器的结构攻击：在 `0x10000` 与 `0x20000` 构造序列号冲突或校验和失效的畸形 `Header` 制造双头视图分叉；在 `LogGuid` 非零时伪造越界或未 1MB 对齐的日志区；篡改 `Region Table` 令 `BAT` 或 `Metadata` 与头区或彼此重叠；借 `HasParent` 外链宿主机路径泄露信息；或在块分配表（BAT）中令多个逻辑扇区指向同一物理偏移制造块别名（Block Aliasing）劫持，以及伪造越界 `FileOffsetMB` 诱发越界访问。

为虚拟磁盘安全准入宿主开发纯 C++17 标准库实现的 VHDX 1.0 嵌入式静态漏洞检测库。头区与区域表校验器按小端序核对 `0x00000` 处 8 字节魔数 `"vhdxfile"`，解析 `0x10000` 与 `0x20000` 两份 4KB `Header`（魔数 `"head"`、清零校验和后验证 CRC-32C、`Version == 1`、`LogVersion == 0`、`LogLength`/`LogOffset` 1MB 对齐）并按有效 CRC-32C 与更高 `SequenceNumber` 裁定活跃头，检出同序列号内容分叉及非零 `LogGuid` 伴随非法日志区；解析 `0x30000` 与 `0x40000` 两份 64KB `Region Table`（魔数 `"regi"`、CRC-32C、`EntryCount <= 2047`），排序扫描拦截未 1MB 对齐、偏移 64 位溢出、侵入前 1MB 头区或日志区及区域间重叠。元数据与 BAT 审计器按标准 GUID 定位 `Metadata` 与 `BAT`：解码 `"metadata"` 表，校验 `File Parameters`（`BlockSize` 为 1MB..256MB 的 2 的幂）、`Virtual Disk Size`（逻辑扇区整数倍且不超配额）、逻辑/物理扇区大小（512 或 4096）并阻断 `HasParent == 1` 外部差分盘；按 `ChunkRatio = (1ULL << 23) * LogicalSectorSize / BlockSize` 区分 BAT 交错的 Payload 与 Sector Bitmap 条目，校验 64 位条目 `State`、保留位与 44 位 `FileOffsetMB`（1MB 对齐且不越出文件尾），通过物理区间冲突扫描检出多逻辑块别名重叠。提交 C++17 头文件、源码、CMake 配置与单元测试，覆盖合规动态 VHDX、双头分叉、区域重叠、外链 `HasParent`、BAT 越界及多块别名重叠检出。

## 实现与构建

纯 C++17 标准库（无第三方依赖），模块划分：

- `include/vhdx_audit/audit.hpp`：公共审计 API、`AuditReport`/`Finding`/`Code` 报告模型。
- `include/vhdx_audit/crc32c.hpp`、`src/crc32c.cpp`：VHDX 使用的 CRC-32C（Castagnoli）。
- `include/vhdx_audit/guid.hpp`、`src/guid.cpp`：Windows 二进制 GUID 布局与标准区域/元数据 GUID。
- `src/header_validator.cpp`：文件魔数、双 Header CRC/版本/日志校验、活跃头裁定与同序号分叉检测。
- `src/region_validator.cpp`：双 Region Table CRC/计数、几何与重叠排序扫描、GUID 定位。
- `src/metadata_bat_auditor.cpp`：Metadata 表与项校验、File Parameters/VDS/扇区、Parent Locator 路径泄露、BAT chunk 交错与别名/越界扫描。
- `src/cli/vhdx_audit_cli.cpp`：命令行准入工具 `vhdx-audit <image.vhdx>`（通过返回 0，检出阻断返回 1）。
- `tests/vhdx_builder.hpp`：确定性 VHDX 镜像构造器（合规镜像 + 各类畸形变异）。
- `tests/test_vhdx_audit.cpp`：20 组单元测试，覆盖任务要求的六类场景及附加负例。

构建与测试：

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
# 或直接运行测试二进制 / CLI：
./build/vhdx_unit_tests
./build/vhdx_audit_cli /path/to/image.vhdx
```

嵌入式集成只需链接 `vhdx_audit` 静态库并调用：

```cpp
#include <vhdx_audit/audit.hpp>
auto report = vhdx_audit::auditFile("image.vhdx");
if (!report.accepted()) { /* 依据 report.findings / report.hasCode(...) 处置 */ }
```

检测结论以 `Code` 枚举与 `Severity`（`Warning`/`Error`/`Critical`）表达；`AuditReport::accepted()` 在存在 Error/Critical 时为 `false`，即准入阻断。
