# DWARF v5 `.debug_line` 编解码与地址反查库

零第三方依赖的 C++17 实现，可嵌入 Profiler、崩溃符号化或诊断运行时。库直接解析 DWARF v5 行号字节码，不调用 `addr2line`、GDB 或其他外部调试器。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

CMake 目标已启用：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror -Wpedantic
```

也可以直接编译测试：

```sh
g++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Wpedantic \
  -Iinclude src/dwarf_line.cpp src/elf.cpp tests/test_dwarf_line.cpp \
  -o dwarf_line_tests
./dwarf_line_tests
```

## 主要组件

- `include/dwarf_line/leb128.hpp`：严格 ULEB128/SLEB128 编解码，限制 64 位范围并拦截截断、超长和溢出。
- `include/dwarf_line/dwarf_line.hpp`：DWARF v5 头部、行状态、序列、索引、解析器和编码器 API。
- `src/dwarf_line.cpp`：头部/表单解析、完整状态机、有序地址索引和编码器实现。
- `include/dwarf_line/elf.hpp` 与 `src/elf.cpp`：最小 ELF32/ELF64、小端/大端节表提取，可直接读取 `.debug_line`、`.debug_line_str` 和 `.debug_str`。
- `tests/test_dwarf_line.cpp`：LEB、v5 表单、DWARF32/64、大端、全部操作码、负行增量、VLIW、多 CU 空洞和畸形流测试。
- `tools/dwarf_line_dump.cpp`：命令行转储与地址查询工具。

## 解析原始 `.debug_line` 字节

```cpp
#include "dwarf_line/dwarf_line.hpp"

std::vector<std::uint8_t> section = /* .debug_line 节原始字节 */;
const dwarf_line::DebugLine table = dwarf_line::parse_debug_line(section);

if (auto hit = table.lookup(pc)) {
    const dwarf_line::LineRow& row = hit->row;
    // row.source_path, row.line, row.column, row.file, row.op_index,
    // row.is_stmt, row.discriminator, row.isa, ...
}
```

`parse_debug_line` 支持一个 `.debug_line` 缓冲区中连续拼接的多个 DWARF 单元。解析失败时抛出 `dwarf_line::DwarfLineError`。

## 直接解析 ELF

```cpp
#include "dwarf_line/elf.hpp"

std::vector<std::uint8_t> elf_image = /* 整个 ELF 文件 */;
const dwarf_line::DebugLine table =
    dwarf_line::parse_elf_debug_line(elf_image);
```

命令行工具同时接受 ELF 文件或裸 `.debug_line` 字节：

```sh
build/dwarf_line_dump /path/to/binary
build/dwarf_line_dump /path/to/binary 0x119c
build/dwarf_line_dump .debug_line 0x1234
```

## 地址反查边界

每条非结束行生成一个半开区间：

```text
[row.address, next_emitted_row.address)
```

序列最后的 `DW_LNE_end_sequence` 行地址作为该序列的排他结束边界。因此：

- `PC == end_sequence.address` 不会匹配到前一条源码行；
- 两个序列或编译单元之间的空洞不会回退匹配到前一个函数末尾；
- `lookup(address)` 使用排序表上的 `std::upper_bound`，复杂度为 `O(log N)`；
- VLIW 的 `(address, op_index)` 操作指针使用 `lookup_operation(address, op_index)` 做 `O(log N)` 精确查询。

VLIW 地址推进采用与 LLVM 一致的公式：

```text
complete_instructions = (op_index + operation_advance) / max_ops_per_instruction
address += minimum_instruction_length * complete_instructions
op_index = (op_index + operation_advance) % max_ops_per_instruction
```

## 编码往返

```cpp
dwarf_line::LineHeader header = dwarf_line::make_default_line_header();
header.address_size = 8;
header.minimum_instruction_length = 1;
header.maximum_operations_per_instruction = 1;
header.line_base = -5;
header.line_range = 14;
header.opcode_base = 13;

header.directory_format = {
    {dwarf_line::DW_LNCT_PATH, dwarf_line::DwForm::String}};
header.directories.push_back(dwarf_line::DirectoryEntry{"src"});

header.file_format = {
    {dwarf_line::DW_LNCT_PATH, dwarf_line::DwForm::String},
    {dwarf_line::DW_LNCT_DIRECTORY_INDEX, dwarf_line::DwForm::UData}};

dwarf_line::FileEntry file;
file.path = "main.cpp";
file.directory_index = 0;
header.files.push_back(file);

dwarf_line::LineProgramEncoder encoder(header);
encoder.emit_set_address(0x1000);
encoder.emit_set_file(0);
encoder.emit_special(1, 1);  // line +1, operation advance +1
encoder.emit_end_sequence();

const std::vector<std::uint8_t> bytes = encoder.finish();
const dwarf_line::DebugLine round_trip = dwarf_line::parse_debug_line(bytes);
```

编码器自动补齐 32/64 位初始长度和 `header_length`，并写入头部描述符表与程序字节。

## 索引兼容说明

DWARF v5 文件表按零基索引设计，但部分生产者（包括当前 GCC 的 DWARF v5 输出）仍保留兼容的重复文件项并让初始 `file=1` 指向第二项。`ParseOptions::file_index_mode` 默认为 `Auto`：优先按 DWARF v5 零基索引直接查找；当原始寄存器值超出表范围时，再按传统一基索引回退。需要严格语义时可显式设置 `FileIndexMode::ZeroBased` 或 `OneBased`。

## 已验证场景

- ULEB128/SLEB128 边界值、往返、截断和 64 位溢出；
- DWARF32 与 DWARF64 初始长度、小端与大端固定宽度；
- `DW_FORM_string`、`DW_FORM_udata`、`DW_FORM_data16` MD5，以及 `DW_FORM_line_strp`；
- 全部 12 个标准操作码、3 个必需扩展操作码和特殊操作码；
- `max_ops_per_instruction=4` 的 VLIW `op_index` 回绕；
- 负行增量、重复地址行、多编译单元、多序列和地址空洞；
- 截断输入、错误长度、非法头部参数、LEB 溢出、扩展长度越界和地址算术溢出；
- 使用本机 `gcc -gdwarf-5` 生成的真实 ELF 与 `addr2line` 边界结果交叉验证。
