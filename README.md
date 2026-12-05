# iso9660_scan

面向离线镜像安全扫描宿主的**可导入 C++17 静态漏洞检测库**：纯 C++17 标准库实现、零第三方依赖，直接对**原始字节缓冲区**剖析 ISO 9660（ECMA-119）与 Rock Ridge / SUSP（RRIP）光盘镜像的解析攻击面。所有解析均为有界读取，畸形/对抗样本不会使调用方崩溃。

## 检测能力

- 卷描述符集：定位 LBA 16 的 PVD（类型 1）、SVD（类型 2）与终止符（255），校验 `CD001` 魔数与版本，解析卷标识、卷空间大小、逻辑块大小、路径表指针与 PVD 内嵌根目录记录。
- 路径表：解析 Type-L（小端）与 Type-M（大端）路径表记录，校验父目录号范围，并逐记录交叉核对两张表的 extent / parent / 名称，识别双端伪装。
- 目录记录：逐字段有界解析长度、双端 extent / data length（ECMA-119 7.3.3）、标志、文件标识与 SUA；核对 LE/BE 副本一致性；按 `33 + 标识长 + 对齐填充` 定位 SUA。
- Rock Ridge / SUSP：遍历 SUA 条目链，识别并语义展开 `SP`、`CE` 续块（28 字节、三组双端字段）、`NM` 扩展名、`SL` 符号链接组件（含 `CURRENT/PARENT/ROOT/CONTINUE` 标志与组件长度越界检查）、`CL`/`PL` 重定位链接与 `RE` 标记；CE 续块可递归展开并做环路/越界分析。
- 图与区间分析：以 visited 状态 + 显式 DFS 环检测保证目录展开必然终止；对 CL/PL 指针图识别非规范重定位环（规范 `P --CL--> T / T --PL--> P + RE` 二元重定位豁免，避免误报）；对全部文件/目录扇区区间做扫描线重叠别名检测。

## 规则目录

| 规则 ID | 严重度 | 含义 |
| --- | --- | --- |
| `ISO9660-TRUNCATED-IMAGE` | Critical | 缓冲区小于 VD 集头部 |
| `ISO9660-NO-VOLUME-DESCRIPTOR` | High | LBA 16 缺少 `CD001` PVD |
| `ISO9660-VD-BAD-MAGIC` / `VD-TRUNCATED` | Medium/High | 卷描述符魔数/版本/截断异常 |
| `ISO9660-ENDIAN-MISMATCH` | High | 双端字段 LE/BE 不一致伪装（PVD、目录记录、CE、CL/PL） |
| `ISO9660-PATHTABLE-*` | Medium/High | 路径表截断/畸形/父号非法/L·M 表冲突 |
| `ISO9660-DIR-RECORD-MALFORMED` | Medium/High | 目录记录长度/固定头/标识异常 |
| `ISO9660-DIR-STREAM-OOB` / `EXTENT-OOB` | High | 目录/文件区间超出镜像 |
| `ISO9660-INTEGER-OVERFLOW` | High | 32 位 LBA+长度运算回绕 |
| `ISO9660-CE-OOB` | High | CE 续块窗口跨扇区/越界 |
| `ISO9660-CE-CYCLE` | Critical | CE 续块指针环路 |
| `ISO9660-RELOC-CYCLE` | Critical | CL/PL 重定位引发目录图环/无限递归 |
| `ISO9660-DIR-GRAPH-CYCLE` | Critical | 普通目录记录构成环 |
| `ISO9660-SECTOR-OVERLAP` | High | 文件/目录扇区区间重叠别名 |
| `ISO9660-NM-NUL-INJECTION` | Critical | NM 名称内嵌 NUL（精确字节定位） |
| `ISO9660-NM-PATH-ESCAPE` | High | NM 含 `/`、`\` 或 `..` 段 |
| `ISO9660-SL-NUL-INJECTION` | Critical | SL 目标组件内嵌 NUL |
| `ISO9660-SL-PATH-ESCAPE` | High | 按所在目录深度解析后 `..` 逃出镜像根 |
| `ISO9660-SL-PARENT-REF` | Medium | SL 含父目录/绝对引用但仍在根内 |
| `ISO9660-SUSP-MALFORMED` | Medium/High | SUSP/SL 条目或组件长度越界 |
| `ISO9660-SCAN-BUDGET` | Info | 触发防御性上限，结果可能不完整 |

每条 `Finding` 含稳定 `rule`、`severity`、人类可读 `title/detail`、`evidence` 键值与一个或多个 `SourceLocation`（绝对字节偏移、所在 LBA、逻辑路径、记录序号）。

## 目录结构

```
include/iso9660scan/iso9660_scan.hpp   # 公共 C++17 API（唯一需要包含的头）
src/                                    # 引擎实现（卷/路径表/目录/SUSP/图/报告）
tools/iso9660_scan_cli.cpp              # 命令行扫描器
tools/gen_samples.cpp                   # 生成正常/攻击样本镜像
tests/                                  # 零依赖测试框架 + 字节级镜像构造器 + 25 个用例
samples/                                # 预生成的正常与攻击样本镜像
CMakeLists.txt                          # 静态库 iso9660_scan + CLI + 测试
```

## 构建与测试

需要 CMake ≥ 3.16 与支持 C++17 的编译器（AppleClang/Clang/GCC 均可），无外部依赖。

```sh
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

`ctest` 包含：25 个单元测试（正常镜像干净扫描、每类攻击精准断言、精确偏移、短记录越界加固、400 个随机缓冲、4 万前缀截断、约 800 次变异、ASan/UBSan 已验证），以及对 CLI 与 13 个样本的端到端测试（共 18 个 CTest 用例）。

## 命令行

```sh
./build/iso9660_scan_cli samples/ce_cycle.iso          # 文本报告
./build/iso9660_scan_cli --json samples/nm_attacks.iso  # JSON 报告
```

退出码：`0` 无 HIGH/CRITICAL；`1` 检出 HIGH/CRITICAL；`2` 用法或文件错误。

## 作为库集成

```cpp
#include "iso9660scan/iso9660_scan.hpp"
using namespace iso9660scan;

ScanOptions options;                 // 可选：深度/记录/CE 跳数上限、开关
ScanResult result = scan_buffer(data, size, options); // 或 scan_bytes / scan_file

for (const Finding& f : result.findings) {
    // f.rule / f.severity / f.locations[0].image_offset / f.evidence
}
if (result.has_severity_at_least(Severity::High)) { /* 拒绝/隔离镜像 */ }
const std::string json = result.to_json();           // 供宿主管道消费
```

CMake 宿主可直接链接本工程目标（已提供别名）：

```cmake
add_subdirectory(path/to/iso9660-scan)
target_link_libraries(my_host PRIVATE iso9660scan::iso9660_scan)
```

也可 `cmake --install build --prefix <prefix>` 安装静态库与头文件。

## 样本

`tools/gen_samples` 用 `tests/image_builder.hpp` 逐字节构造，可重新生成到任意目录：

```sh
./build/gen_samples build/samples
```

预生成样本见 `samples/`（`normal.iso` 为含 PVD+SVD、SP/NM/安全 SL/无环 CE 链的干净镜像；其余 12 个分别覆盖 CE 环/越界、CL 环、PL 环、扇区重叠、NM/SL 注入与逃逸、SL 组件越界、双端伪装、整数溢出、规范重定位误报对照）。

## 安全与终止性设计

- 所有跨缓冲区读取经 `ptr_at`/`span` 边界检查；SUSP/SL/路径表长度字段先校验再推进。
- LBA×扇区、窗口 `start+length`、扇区端均用 64 位运算并显式检测 32 位回绕。
- 目录展开使用入队去重 + 处理集合；CE 使用已完成/活动窗口集合与跳数预算；图环通过 DFS 着色上报，扫描本身不依赖递归深入恶意环。
- 公共入口 `scan_buffer` 设有 `try/catch(...)` 兜底，任何意外都返回带 `ISO9660-INTERNAL-ERROR` 的结果而非崩溃。

## 范围说明

面向原始 2048 字节扇区的 CD-ROM 镜像缓冲；Joliet/UCS-2 文件名仅做结构解析（不做 Unicode 解码），UDF/HFS/El Torito 不在本库规则范围内。
