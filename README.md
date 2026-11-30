# kmod_verifier

`kmod_verifier` 是一个零外部依赖的 C++17 核验库，用于在受保护 Linux 内核
模块加载器映射 `ET_REL` x86-64 `.ko` 之前，对原始 ELF64 字节流执行解析、
段布局规划、W^X 隔离检查和重定位静态试算。

库不依赖 libelf、zlib 或任何测试框架，仅使用 C++ 标准库。公开接口位于
`include/kmod_verifier/verifier.hpp`，实现编译为 `libkmod_verifier.a`。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

库和目标测试均以以下选项编译，零告警：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

## 快速使用

```cpp
#include "kmod_verifier/verifier.hpp"

#include <cstdint>
#include <vector>

std::vector<std::uint8_t> module_bytes = /* untrusted .ko bytes */;

kmod_verifier::VerificationOptions options;
options.base_address = 0xffffffffc0000000ULL;

// 静态试算需要导出符号的假定地址；实际加载器可在最终地址确定后重跑。
options.authorized_exports.emplace("printk", 0xffffffff81000000ULL);
options.authorized_exports.emplace("kmalloc", 0xffffffff81100000ULL);

const kmod_verifier::VerificationReport report =
    kmod_verifier::VerifyElf64Relocatable(module_bytes, options);

if (!report.ok()) {
    // report.diagnostic.code / file_offset / section_index / message
    return false;
}

// report.layout 中每项都是页对齐、互不重叠的独立 VMA。
// 安装页表前可再次复检：
const kmod_verifier::Diagnostic page_check =
    kmod_verifier::ValidatePageIsolation(report.layout);
if (!page_check.ok()) {
    return false;
}
```

`VerificationReport` 同时提供解析后的节区信息、VMA 布局和逐条重定位试算结果，
便于加载器直接构建页表或审计日志。

## 核验规则

### ELF 与表结构

- 仅接受 ELFCLASS64、小端、`EV_CURRENT`、`ET_REL`、`EM_X86_64`。
- 拒绝扩展节区计数/索引，严格要求 64 字节 ELF 头与节区头。
- ELF 头、程序头表、节区头表、所有文件承载节区必须位于镜像内。
- 所有 `sh_offset + sh_size` 均进行无符号 64 位回绕检查。
- 文件承载区域之间以及与 ELF/节区头表之间不得重叠。
- `.shstrtab`、`.strtab` 及所有 `SHT_STRTAB` 必须非空且以 NUL 结尾。
- 解析所有 `SHT_SYMTAB`，符号名必须在链接的字符串表内以 NUL 结尾；
  `st_shndx`、`st_value`、`st_size` 必须落在合法节区范围内。
- 解析所有 `SHT_RELA`，要求 `sh_link` 指向符号表、`sh_info` 指向可加载
  目标节区，并且每个 24 字节表项都在文件范围内。

### 4KB VMA 与 W^X

每个 `SHF_ALLOC` 节区都被规划到独立的 4KB 对齐 VMA。布局按权限顺序生成：

1. 只读可执行：`.text` 及带 `SHF_EXECINSTR` 的节区。
2. 只读数据：`.rodata`、`.ro_after_init`、`.data..ro_after_init` 及普通只读节区。
3. 可读写不可执行：`.data`、`.bss` 及带 `SHF_WRITE` 的节区。

以下情况直接拒绝：

- 任意节区同时具有 `SHF_WRITE` 和 `SHF_EXECINSTR`。
- `.text` 不可执行，或 `.data`/`.bss` 可执行。
- VMA 未按 4KB 对齐、范围溢出或互相重叠。
- 不同权限 VMA 共享同一 4KB 页。

由于每个节区单独页对齐并以页为单位推进，不同权限节区不会共享页边界，
同一权限节区也不会以可被权限切换利用的方式混排。

### 重定位

支持并静态试算以下 x86-64 类型：

| 类型 | 公式 | 宽度 | 可接受范围 |
| --- | --- | ---: | --- |
| `R_X86_64_64` | `S + A` | 8 | 无符号 64 位 |
| `R_X86_64_PC32` | `S + A - P` | 4 | 有符号 32 位 |
| `R_X86_64_PLT32` | `S + A - P` | 4 | 有符号 32 位 |
| `R_X86_64_32` | `S + A` | 4 | 无符号 32 位 |
| `R_X86_64_32S` | `S + A` | 4 | 有符号 32 位 |

其中 `S` 为节区布局地址加符号值，`P` 为目标节区布局地址加 `r_offset`，
未定义符号的 `S` 来自授权导出符号表。

每条重定位还会检查：

- `r_offset` 小于目标节区大小，且 `r_offset + width` 不跨节区尾部。
- 目标节区必须为 `SHF_ALLOC`，且不能是只读数据节区。
- 已定义符号必须指向可加载节区；未定义符号必须存在于授权白名单。
- 试算结果必须完整落入目标字段宽度，拒绝有符号/无符号截断。

## 错误处理

所有验证失败通过 `Diagnostic` 返回，库不主动抛异常。`ErrorCode` 区分结构损坏、
范围溢出、W^X 违规、页权限混排、未授权符号和重定位截断等原因，
`message` 提供可记录的上下文。

## 范围限制

- 不支持 `SHT_REL`、ELF32、大端或扩展节区索引。
- 非 `ET_REL` 可执行/共享对象不在此接口范围内。
- 本库验证和规划，不负责实际内存分配、页表写入或重定位字节落盘；
  加载器应在安装页表前调用 `ValidatePageIsolation`，并严格按报告执行。
