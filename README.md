# ELF64 Dynamic Hash Auditor

一个零第三方依赖、可嵌入的 C++17 静态库，用于审计不受信任 ELF64
小端可执行文件或共享库中的 `PT_DYNAMIC`、`DT_GNU_HASH`、`DT_HASH`、
`DT_SYMTAB`、`DT_STRTAB` 与 `DT_VERSYM`。

## 构建

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

库目标为 `elf_audit`，CMake 别名是 `elf_audit::elf_audit`。源码和测试均以
`-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译。

## 接口

```cpp
#include "elf_audit/elf_audit.hpp"

std::vector<std::uint8_t> image = LoadUntrustedFile();
elf_audit::AuditReport report = elf_audit::audit_elf64(image);

if (!report.ok) {
  for (const auto& diagnostic : report.diagnostics) {
    // diagnostic.code / offset / message
  }
}
```

`AuditReport` 同时返回完整动态符号数、GNU `symoffset`、是否有
`DT_HASH`/`DT_VERSYM`，以及 GNU/SysV 两个哈希视图中的可查找全局导出集合。

默认要求存在 `DT_GNU_HASH`，`DT_HASH` 可选，但符号总数必须来自 `DT_HASH`
的 `nchain` 或匹配的 `SHT_DYNSYM` 大小，否则审计失败，避免尾部未入链符号
借推导出的较小 `nsyms` 逃逸。若接受该弱保证，可显式允许从 GNU 链末端推导，
报告会以 `symbol_count_inferred == true` 标记：

```cpp
elf_audit::AuditOptions options;
options.require_authoritative_symbol_count = false;
```

## 审计边界

- 只接受 ELF64 小端 `ET_EXEC`/`ET_DYN`，所有 Program Header、动态表和字符串
  访问均有显式溢出检查与文件边界检查。
- 建立 `PT_LOAD` 的 VA-to-file 映射，拒绝虚拟地址或文件范围重叠，并要求
  `DT_SYMTAB`、`DT_STRTAB`、`DT_HASH`、`DT_GNU_HASH`、`DT_VERSYM` 完整落在
  同一个只读（`PF_R` 且非 `PF_W`）`PT_LOAD` 中。
- 严格校验 GNU 哈希头、2 的幂 Bloom 大小、`bloom_shift < 64`、桶头单调性、
  桶索引范围、链终止位、链覆盖唯一性、DJB 哈希、Bloom 双位以及
  `[symoffset, nsyms)` 完整覆盖。
- 检测 `symoffset` 之前被抬高的已定义全局/弱符号，防止利用伪造偏移隐藏导出。
- SysV 哈希先验证全部 bucket/chain 条目边界，再用全局访问集合阻断链环、自环
  和跨桶合并，并逐符号复核 DJB 桶选择。
- 全部动态符号的 `st_name` 必须满足 `st_name < DT_STRSZ` 且在字符串表范围内
  存在 NUL 终止符。
- 同时存在两张哈希表时，比较两张表中可查找的全局导出名称集合，拒绝 Ghost
  Export 和双视图不一致。

## 测试覆盖

`tests/elf_audit_tests.cpp` 不依赖磁盘上的系统 ELF 文件或第三方测试框架，
现场构造 ELF64 镜像，覆盖：

- 合法 `.so` 风格镜像与 GNU/SysV 双哈希全量验证
- Bloom 位清零的导出符号隐藏
- GNU 桶头乱序
- GNU 链缺失低位终止符并越界
- SysV 链自环
- GNU/SysV 导出视图不一致
- `st_name` 越界与范围内无 NUL 终止
- `symoffset` 之前隐藏全局定义
- 哈希表落在可写 `PT_LOAD`
- `PT_LOAD` 重叠
