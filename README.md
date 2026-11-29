# elfsec — ELF64 供应链二进制安全门禁静态库

`elfsec` 是一个可嵌入加载器/发布流水线的 C++17 静态库，在放行 ELF64
共享库或 PIE 可执行文件之前执行三类静态安全审计。零第三方依赖，仅使用
C++17 标准库，并以 `-std=c++17 -Wall -Wextra -Wconversion -Werror`
零告警编译。

## 审计能力

### 1. ELF64 结构与边界映射

- 校验 `\x7fELF` 魔数、`EI_CLASS == 2`（ELF64）、`EI_DATA == 1`
  （小端）以及 `EV_CURRENT` 版本。
- 校验程序头表本身、每个 `PT_LOAD` / `PT_DYNAMIC` / `PT_GNU_RELRO`
  的文件区间 `[p_offset, p_offset+p_filesz)` 与虚拟区间
  `[p_vaddr, p_vaddr+p_memsz)` 均无 64 位回绕且不越出文件长度。
- 自 `PT_DYNAMIC` 解析 `DT_RELR/RELRSZ/RELRENT`、`DT_RPATH`、
  `DT_RUNPATH`、`DT_STRTAB/STRSZ`、`DT_PLTGOT`、
  `DT_INIT_ARRAY/INIT_ARRAYSZ`、`DT_FINI_ARRAY/FINI_ARRAYSZ`、
  `DT_FLAGS`、`DT_FLAGS_1`，要求 `DT_NULL` 终止。
- 通过 `PT_LOAD` 建立精确的 VA 到文件偏移映射，所有翻译都做
  回绕与 `filesz` 支撑校验。

### 2. DT_RELR 压缩位图审计

- 要求 `DT_RELRENT == 8`、`DT_RELRSZ` 为 8 的非零倍数，且整张 RELR
  表落在可读 `PT_LOAD` 内并由文件内容支撑。
- 偶数项（地址项）设置基准 `where = entry`，重定位该地址后前进 8 字节；
  奇数项（位图项）按高 63 位逐位重定位 `where + (bit-1)*8`，随后
  `where` 前进 `63*8 = 504` 字节。
- 阻断：首项即为位图（无基准地址）、基准非 8 字节对齐、任意
  64 位回绕（地址项加 8、位图目标、位图推进 504）、目标 8 字节落入
  非可写段或 `PF_X` 可执行段，以及同一虚拟地址被重复重定位。

### 3. 搜索路径与 PT_GNU_RELRO 覆盖审计

- 从 `DT_STRTAB` 安全提取 NUL 终止字符串（越界或未终止均报错），按
  `:` 切分 `DT_RPATH` / `DT_RUNPATH`，阻断：
  - 空路径项（首尾或连续 `::`，等价当前目录）；
  - 相对路径（仅允许绝对路径 `/...` 与 `$ORIGIN/`、`${ORIGIN}/`）；
  - 含 `..` 路径分量的穿越路径；
  - 指向 `/tmp`、`/var/tmp`、`/dev/shm` 等可写临时目录的路径；
  - `DT_RPATH` 存在本身（默认告警，`AuditOptions::disallow_rpath`
    可升级为阻断错误）。
- 核验 `PT_GNU_RELRO` 完整覆盖 `.dynamic`、`.init_array`、
  `.fini_array`；在 Full RELRO（`DF_BIND_NOW` 或 `DF_1_NOW`）下
  额外要求覆盖 `.got` / `.got.plt`（无节表时回退到 `DT_PLTGOT`
  指针单元）。任何缺口都会以 `Finding` 精确报告暴露的 VA、文件偏移
  与字节数。

## 仓库结构

```
include/elfsec/elf_audit.h   公共 API 与 FindingCode 枚举
src/elf_audit.cpp            全部审计实现
tests/elf_builder.h          测试用合成 ELF64 镜像生成器
tests/test_elf_audit.cpp     单元测试（自带极简断言框架，无第三方依赖）
CMakeLists.txt               静态库与测试目标
```

## 公共接口

```cpp
#include "elfsec/elf_audit.h"

// 审计内存中的 ELF 镜像
elfsec::AuditReport report = elfsec::audit_elf(data, size);

// 或直接审计磁盘文件
elfsec::AuditOptions options;
options.disallow_rpath = true;
elfsec::AuditReport report = elfsec::audit_file("/path/to/lib.so", options);

if (!report.ok) {
  for (const auto& f : report.findings) {
    // f.code / f.severity / f.message / f.va / f.file_offset / f.size
  }
}
```

`AuditReport::find(FindingCode)` 可按稳定枚举码检索具体问题；
`report.full_relro` 标识对象是否处于 Full RELRO 模式。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

也可以直接用严格编译参数编译：

```sh
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror \
        -Iinclude -c src/elf_audit.cpp
```

## 测试覆盖

单元测试通过 `tests/elf_builder.h` 在内存中合成完整的 ELF64 PIE
（含程序头、节表、`.dynamic`、多段 `DT_RELR` 与 `$ORIGIN/lib`
`DT_RUNPATH`），并逐字节篡改构造攻防样本，覆盖：

- 合法 Full-RELRO PIE 全量通过；
- RELR 前导位图、地址/位图回绕、非对齐基准、改写 `PF_X` 段、
  非可写目标、地址项与位图重复目标、`RELRSZ`/`RELRENT` 非法、
  表越界；
- `DT_RPATH` 告警与硬阻断、空段、相对路径、`..` 穿越、临时目录劫持；
- `PT_GNU_RELRO` 漏覆盖 `.init_array` / `.dynamic` / `.got(.plt)`、
  缺失 RELRO、Partial RELRO 不强制覆盖 GOT；
- 魔数/类别/字节序错误、截断镜像、程序头与段越界、缺失
  `PT_DYNAMIC`、空输入与文件打开失败。
