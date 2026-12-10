# matstream

`matstream` 是一个可嵌入的 C++17 流式 MATLAB Level 5 MAT-File（v5，未压缩）解析库。
它增量消费任意切分的字节片段，通过同步回调产生文件头、矩阵类型与维度、数值分片、稀疏索引、
元胞元素和结构体字段事件。解析器不保存输入流，也不按矩阵长度分配内存。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
(cd build && ctest --output-on-failure)
```

产物为静态库 `matstream`，公开头文件为 `include/matstream/matstream.hpp`。

## 快速使用

```cpp
#include <matstream/matstream.hpp>

matstream::StreamParser parser(
    [](const matstream::Event& event) {
        if (event.kind == matstream::EventKind::numeric_chunk) {
            const auto& chunk =
                std::get<matstream::NumericChunkEvent>(event.data);
            if (chunk.element_type == matstream::ElementType::double_) {
                const double* values = chunk.values<double>();
                // values 已转换为宿主字节序，仅在当前回调内有效。
            }
        }
        return true;  // 返回 false 会安全停止解析。
    });

while (/* 从网络、文件或内存映射获得一块输入 */) {
    if (!parser.feed(input, input_size)) {
        break;
    }
}

if (!parser.finish()) {
    if (parser.error()) {
        // error->code / error->offset / error->message
    }
}
```

`feed` 可以在任意字节位置调用。事件中的 `ordinal`、`offset`、分片边界和值只取决于输入字节与
`ParserConfig`，不取决于 `feed` 的切分方式。`finish()` 表示不会再有输入，用于判定合法的流结束
或中途截断。

## 事件与生命周期

| 事件 | 关键内容 |
| --- | --- |
| `file_header` | 字节序、版本 `0x0100`、116 字节描述文本 |
| `matrix_begin` / `matrix_end` | 矩阵标签偏移、负载范围、嵌套深度、是否顶层 |
| `array_flags` | MATLAB 类、复数/逻辑/global 标志、稀疏 `nzmax` |
| `dimensions` | 各维长度与元素总数 |
| `array_name` | 矩阵名称 |
| `numeric_chunk` | 实部/虚部/字符/稀疏数值的类型、分片元素数与本地字节序数据 |
| `sparse_index_chunk` | 行索引 `ir` 或列指针 `jc` 的类型、分片元素数与本地字节序数据 |
| `cell_element` | 元胞线性索引（列优先）及总元素数 |
| `struct_field_table` | 字段名长度、字段数、结构体元素数及字段名表 |
| `struct_field` | 结构体元素索引、字段索引、字段名 |
| `error` | 错误码、首个违规字节偏移、诊断信息 |

数值事件的 `data` 指向解析器内部固定分片缓冲，或在零拷贝路径下指向本次 `feed` 的输入。
该指针只在当前回调期间有效；跨回调保存时必须复制。`struct_field_table.names` 在该矩阵的
后续字段事件期间有效，矩阵结束后失效。

### 确定性分片

`ParserConfig::numeric_chunk_bytes`（默认 64 KiB）决定数值/索引事件的分片上限。实际分片按
元素宽度向下取整，并使用“已消费负载字节”推进边界，因此同一配置下，无论输入如何切分，都会得到
相同的事件序列、分片偏移和解码值。

### 资源上限

默认配置下：

- 数值负载零缓存，只有至多一个 64 KiB 的转换缓冲；
- `max_nesting = 64`，嵌套矩阵栈为常数级；
- `max_dimensions = 64`；
- `max_metadata_bytes = 16 MiB`，该预算覆盖所有尚未释放的结构体字段名表和当前元数据元素。

因此常驻内存与矩阵数量、矩阵总大小无关，仅受固定配置和并发结构体元数据约束，默认低于 64 MiB。

## 错误语义

发生错误后解析器进入失败状态，不再消费输入，也不会继续产生普通事件。`error->offset` 是所有错误
判断中定位到的首个违规字节，例如：

- 非法版本号：版本字段中首个不构成 `0x0100` 的字节；
- 非法字节序标记：`126` 或 `127` 中首个非法字符；
- 越界子元素长度：标签的长度字段起始字节；
- 非规范对齐：缺失/不足的填充起点，或首个非零填充字节；
- 超限嵌套：打开超限矩阵的标签起始字节；
- 中途截断：`finish()` 时第一个缺失字节（即已消费长度）。

错误码包括 `invalid_version`、`invalid_endian_marker`、`invalid_element_type`、
`unsupported_compressed_element`、`element_out_of_bounds`、`noncanonical_alignment`、
`nesting_too_deep`、`metadata_limit_exceeded`、`invalid_array_flags`、
`invalid_matrix_structure`、`length_mismatch`、`invalid_dimension`、
`invalid_sparse_index` 和 `truncated_input`。

默认启用 `require_zero_padding = true`。对兼容非零填充的历史文件，可在 `ParserConfig` 中关闭。

## 支持范围

- MATLAB Level 5 MAT-File，动态大端/小端；
- 8 字节标准标签和 4 字节紧凑标签，且标签可在任意字节处跨 `feed`；
- 稠密实数/复数矩阵，包含 `int8` 到 `uint64`、`single`、`double` 类型；
- 压缩列稀疏矩阵的 `ir`、`jc`、实部和虚部；
- 递归元胞、结构体字段名表与结构体数组字段值；
- 多个连续顶层矩阵。

压缩元素（`miCOMPRESSED`，MAT v7.3/HDF5 或压缩 v5）不在本库范围，会以
`unsupported_compressed_element` 在元素标签处拒绝。

## 基准

```bash
./build/matstream_benchmark 1024
./build/matstream_benchmark 1024 big   # 强制大端数据，包含逐元素字节交换
```

基准流式生成单个大矩阵，报告吞吐与进程峰值 RSS。解析器本身不为数值负载分配按矩阵大小增长的内存。
