# step21

零依赖、C++20、CMake 可嵌入的 ISO 10303-21（STEP Part 21 第三版）
流式解析库。它直接消费任意分块的物理交换文件字节流，不要求 UTF-8
字符、转义序列、注释、字符串或语句落在同一个分块中。

## 能力

- 状态机校验 `ISO-10303-21;`、`HEADER`、一个或多个
  `DATA` / `ANCHOR` / `REFERENCE` 段以及 `END-ISO-10303-21;`。
- 跳过跨分块的 `/* ... */` 注释。
- 解析 `#id` 简单实体和 `(A(...)B(...))` 复合实体。
- 还原任意深度参数表、typed parameter、`$`、`*`、枚举字面量、实体引用。
- 字符串：双写单引号 `''`、`\\`、`\S\`、`\X\hh`、`\X2\...\X0\`、
  `\X4\...\X0\`，输出 UTF-8；支持 UTF-16 surrogate pair。
- 二进制串：首半字节为 0..3 的填充位数，输出原始十六进制字节和有效位数。
- 识别空流、合法但空的 `DATA` 段、缺失 `ENDSEC;` 的截断段。
- 所有诊断携带零基字节偏移、一基行号和一基字节列号。
- 非法编号、未闭合字符串/注释、超深嵌套、超大 token/语句、坏语句均会报告，
  并尽量重同步到下一语句、实体或段界。
- 可连续解析首尾拼接的多个交换文件。
- 无第三方依赖；公共头文件只依赖 C++ 标准库。

## 构建

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

作为子目录嵌入：

```cmake
add_subdirectory(external/step21)
target_link_libraries(your_target PRIVATE step21::step21)
```

安装后可使用 `find_package(step21 CONFIG REQUIRED)` 和
`step21::step21`。

## 快速开始

```cpp
#include <step21/parser.hpp>

struct Sink final : step21::EventSink {
    void on_entity(step21::Entity&& entity) override {
        // entity.id, entity.name, entity.parameters ...
    }
    void on_diagnostic(const step21::Diagnostic& diagnostic) override {
        // diagnostic.code, diagnostic.location ...
    }
};

Sink sink;
step21::Parser parser(sink);
while (auto chunk = input.read_some()) {
    parser.feed(chunk); // 可在任意字节处切分
}
parser.finish();
```

已有完整缓冲区时：

```cpp
const step21::Statistics stats = step21::parse(buffer, sink);
```

`feed()` 只保留当前 token/语句以及当前实体，不保留历史输入。
`options.materialize_values = false` 可关闭参数值构造，同时仍校验语法、
实体编号、名称和段结构，适合建立索引或做高吞吐预扫描。

## 事件与值模型

`EventSink` 按顺序收到：

1. `on_document_begin`
2. 每个段 `on_section_begin` / `on_section_end`
3. `on_entity`、`on_anchor`、`on_reference`
4. `on_document_end`
5. 任意时刻的 `on_diagnostic`

`Entity`：

- 简单实体：`name` + `parameters`。
- 复合实体：`is_complex == true`，各组件在 `parts`。
- `has_id`、`id`、`location`。

`Value::kind` 对应：

| kind | 含义 | 主要字段 |
| --- | --- | --- |
| `Null` | `$` | |
| `Derived` | `*` | |
| `Integer` / `Real` | 数字 | `text` 保留源词法形式 |
| `String` | 已解码 UTF-8 字符串 | `text` |
| `Binary` | 二进制串 | `binary.unused_bits`、`binary.bytes`、`binary.bit_length()` |
| `Enumeration` | `.NAME.` | `text == "NAME"` |
| `Reference` | `#id` | `reference` |
| `Typed` | `TYPE(...)` | `text`、`values` |
| `List` | `(...)` | `values` |

数字可通过 `as_integer()` / `as_real()` 转换。大型或精确数值应直接使用
`text`，避免浮点丢失。

## 诊断与恢复

`Diagnostic::location.byte` 是零基字节偏移；`line`、`column` 从 1 开始，
列按字节计数。`recovered == true` 表示解析器已找到后续语句/段界并继续。

主要错误码：

- `EmptyStream`
- `ExpectedSignature` / `ExpectedHeader` / `MissingHeader`
- `MissingEndSection` / `MissingEndFile`
- `InvalidReference` / `InvalidEntity` / `InvalidStatement`
- `InvalidNumber` / `InvalidEnumeration` / `InvalidBinary`
- `InvalidEscape` / `InvalidUnicodeEscape`
- `UnterminatedString` / `UnterminatedBinary` / `UnterminatedComment`
- `NestingTooDeep` / `TokenTooLarge` / `StatementTooLarge` /
  `ValueLimitExceeded`
- `UnexpectedCharacter` / `UnexpectedToken` / `MissingSemicolon`

段内语法错误会在顶层 `;` 处恢复；如果错误导致语句无法找到分号，解析器会
继续跟踪括号深度，并在后续实体或 `ENDSEC;` 等段界重新同步。

## 默认资源上限

所有上限均可在 `step21::Options` 中调整：

| 选项 | 默认值 |
| --- | --- |
| `max_nesting_depth` | 128 |
| `max_token_bytes` | 4 MiB |
| `max_statement_bytes` | 8 MiB |
| `max_values_per_statement` | 65536 |
| `allow_utf8_bom` | true |
| `allow_concatenated_files` | true |
| `accept_lowercase_keywords` | true |
| `materialize_values` | true |

默认上限让正常流式解析的工作集远低于 24 MiB。仓库中的
`step21_memory_benchmark` 会持续生成并解析数据，不保留整份输入，
并检查进程峰值 RSS。

## 验证与基准

```sh
# 功能、分块等价、随机压力
ctest --test-dir build --output-on-failure

# ASan + UBSan
cmake -S . -B build-asan \
  -DSTEP21_ENABLE_ASAN=ON -DSTEP21_ENABLE_UBSAN=ON \
  -DCMAKE_BUILD_TYPE=Debug
cmake --build build-asan -j
ctest --test-dir build-asan --output-on-failure

# 吞吐
cmake -S . -B build-bench -DSTEP21_BUILD_BENCHMARK=ON \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build-bench -j
build-bench/step21_benchmark 200000

# 常驻内存
build-bench/step21_memory_benchmark 2000000
```

测试覆盖：整块解析、所有二分割点、逐字节输入、CRLF/BOM 切分、跨转义切分、
复合实体、段参数、ANCHOR/REFERENCE、空 DATA、空流、缺失 ENDSEC/END-ISO、
错误重同步以及随机字节压力。测试中的整块路径和逐字节路径必须产生完全相同的
事件轨迹。

基准机为 Apple Silicon。包含长字符串/二进制负载的记录实测可超过
900 MiB/s；参数密集记录在 `materialize_values=false` 时约 230 MiB/s，
完整物化时约 150 MiB/s。吞吐随记录密度、字符串长度和编译器优化级别变化。
