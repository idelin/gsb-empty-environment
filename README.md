# Prefetch SCCA 静态安全分析组件

面向主机入侵检测引擎的 C++17 纯标准库组件，用于对未压缩的 Windows Prefetch（SCCA）执行轨迹做静态边界与取证完整性检查。组件不依赖 Windows API 或第三方库，可直接嵌入采集端、离线分析服务或 CI 测试。

## 检查能力

- 校验版本字段 `17 / 23 / 26 / 30` 与偏移 `0x04` 处的 `SCCA` 魔数。
- 校验偏移 `0x0C` 的头部声明文件总长与实际输入长度一致。
- 从 `0x54` 起读取四个节区描述符：
  - File Metrics：偏移 `0x54`、条目数 `0x58`；v17 记录步长 20，v23/v26/v30 为 32。
  - Trace Chains：偏移 `0x5C`、条目数 `0x60`；记录步长 12，`next` 为 `UINT32_MAX` 表示链尾。
  - Filename Strings：偏移 `0x64`、字节长度 `0x68`。
  - Volumes Information：偏移 `0x6C`、卷数 `0x70`、节区总大小 `0x74`。
- 对四个节区执行整数安全的边界检查和六组两两半开区间重叠检测。
- 校验 Filename Strings 的 UTF-16LE 起始对齐、表长度偶对齐、NUL 终止、Metric 引用偏移/字符数范围、终结符和嵌入 NUL。
- 校验 Trace Chain 的 `next` 索引范围，并用迭代式三色 DFS 检测自环与多节点环路。
- 计算最高有效节区末端之后的未覆盖字节，检测追加在文件尾部的隐藏载荷；即使攻击者同步改写头部声明长度，仍可依据节区区间发现尾部数据。
- 识别 `MAM` 压缩容器并给出明确发现，避免把 Xpress-Huffman 压缩数据误当作 SCCA 结构解析。
- 返回结构化 `Report`、文本报告和 JSON 报告；所有解析路径均不依赖异常处理来控制畸形输入。

## 目录结构

- `include/prefetch_safety/prefetch_safety.hpp`：公共 API 与报告模型。
- `src/prefetch_safety.cpp`：小端读取、格式画像、边界/重叠、字符串、链表和尾部检测实现。
- `tests/test_prefetch_safety.cpp`：零依赖断言测试与四版本合成样本构造器。
- `tools/prefetch_audit.cpp`：命令行审计工具。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure
./build/prefetch_tests
```

命令行审计：

```sh
./build/prefetch_audit path/to/SAMPLE.pf
./build/prefetch_audit --json path/to/SAMPLE.pf
```

CLI 在成功完成分析且没有 `error/critical` 发现时返回 `0`；存在结构化畸形/高危发现时返回 `1`；无法读取文件时返回 `2`。

macOS 环境若 `/usr/bin/ar` 是受 `xcode-select` 控制的占位程序，CMake 会在存在 CommandLineTools 时自动使用 `/Library/Developer/CommandLineTools/usr/bin/ar`。也可以显式传入：

```sh
cmake -S . -B build \
  -DCMAKE_AR=/Library/Developer/CommandLineTools/usr/bin/ar \
  -DCMAKE_RANLIB=/Library/Developer/CommandLineTools/usr/bin/ranlib
```

## 嵌入式用法

```cpp
#include "prefetch_safety/prefetch_safety.hpp"

std::vector<std::uint8_t> bytes = /* 采集到的 Prefetch 字节 */;
prefetch_safety::Report report = prefetch_safety::analyze(bytes);

if (report.has_code(prefetch_safety::FindingCode::SectionsOverlap) ||
    report.has_code(prefetch_safety::FindingCode::ChainCycle) ||
    report.has_code(prefetch_safety::FindingCode::TrailingData)) {
    // 送入检测引擎的告警/取证流程
}
```

也可以使用 `prefetch_safety::analyze(data, size)` 处理自有缓冲区，或使用 `prefetch_safety::analyze_file(path)` 直接读取文件。

## 测试覆盖

测试通过内存合成符合上述布局的 v17/v23/v26/v30 正常样本，每个版本均断言零发现、节区边界、字符串解析、链尾和无尾部数据。畸形载荷覆盖：

- 空输入、错误 SCCA 魔数、不支持版本、描述符截断。
- 头部声明长度不一致、追加尾部载荷、同步篡改声明长度后的隐藏尾部。
- Metric 计数伪造导致节区越界、字符串长度字段越界。
- 四个节区全部两两重叠（断言六组重叠）和单节区偏移越界。
- UTF-16 偏移错位、字符串引用越界、缺少 NUL、奇数字节表和表起始错位。
- Trace Chain 索引等于计数、超大索引、自环和双节点环路。
- `MAM` 容器识别以及文件读取往返。

当前组件聚焦题目要求的 SCCA 静态结构安全分析；Windows 10/11 常见的 `MAM`/Xpress-Huffman 压缩 Prefetch 应先解压为 SCCA 负载后再调用本组件。
