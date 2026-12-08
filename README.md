# toml_stream

零依赖、头文件式的 C++20 增量 TOML 1.0 风格状态机。输入按任意字节切片送入，解析器不保存整份配置文本，内部工作区不进行堆分配，解析器对象本身不超过 64 KiB。

## 快速使用

```cpp
#include "toml_stream.hpp"

#include <iostream>

toml_stream::Parser parser([](const toml_stream::Event& event) {
    for (const auto part : event.path) {
        std::cout << part << '.';
    }
    std::cout << " @ " << event.span.begin.line << ':'
              << event.span.begin.column << '\n';
});

for (std::string_view chunk : chunks_from_network()) {
    if (!parser.feed(chunk)) {
        const toml_stream::Error& error = parser.error();
        std::cerr << error.message << " at byte "
                  << error.position().byte << '\n';
        break;
    }
}
if (!parser.failed() && !parser.finish()) {
    const toml_stream::Error& error = parser.error();
    std::cerr << error.message << " at byte "
              << error.position().byte << '\n';
}
```

`feed` 可接受 `std::string_view`、`std::string`、`C` 字符串、`std::span<const char>` 或 `(const char*, size_t)`。空的中间切片不会改变状态。成功后调用一次 `finish()`；再次 `feed` 会以 `already_finished` 失败。

## 事件模型

- `EventKind::table`：普通表头 `[a.b]` 闭合时触发。
- `EventKind::array_table`：表数组头 `[[a.b]]` 闭合时触发。
- `EventKind::key_value`：值完整结束时触发，包括行内表内部的键值对。
- `Event::path` 是已解码的点分键路径；行内表会包含其外层键。
- `Event::span` 覆盖整个表头或键值表达式，`key_span`、`value_span` 分别给出键与值范围。
- 裸标量（整数、浮点、布尔、日期时间）的原文可在回调期间通过 `value_text` 读取。字符串原文/解码内容不复制到内部缓冲，使用 `value_span` 与 `string_style` 描述。
- `ValueKind` 区分字符串、整数、浮点、布尔、偏移日期时间、本地日期时间、日期、时间、数组和行内表。
- `Event::path` 和 `Event::value_text` 中的视图仅在回调期间保证有效；需要长期保留时请复制。

`Position` 的行、列均从 1 起算；列按输入字节计数。`byte` 为绝对 0 起算偏移。所有 `SourceSpan` 使用半开区间 `[begin, end)`，因此 `end.byte - begin.byte` 是覆盖的字节数。可按需通过 `Parser(EventCallback, Position)` 指定首字节的行列与偏移。

## 增量与错误语义

状态机逐字节推进，表头、引号、三引号、转义、行内表、数组和标量终止判断均可跨切片保存。单字节、任意素数块或整文件喂入产生相同事件与位置。

以下情况立即失败并停止消费后续输入：

- 表重复定义：`table_redefinition`
- 点分键隐式表被显式表头重新打开：`dotted_key_conflict`
- 行内表出现换行：`newline_in_inline_table`
- 孤立或任何代理码点转义：`lone_surrogate`
- 其他语法错误、重复键、未终止结构或存储耗尽

`Error::span` 标出触发错误的源字节。表冲突定位在提交该表头的 `]`，行内表换行定位在换行字节，代理码点定位在完整 `\u`/`\U` 转义范围。

## 内存与性能

- `Parser` 使用固定 64 KiB 后备区，路径节点、键字节、标量前瞻和内部工作区均在其中。超出时返回 `memory_limit`，不会继续分配。
- 键与值字符串不会被整份缓存；超长字符串按字符流式扫描。
- `sizeof(toml_stream::Parser) <= 65536` 由编译期 `static_assert` 保证。
- 最大路径段数和值嵌套深度均为 128。

在 Release 构建下，`bench/throughput.cpp` 对大字符串、注释、紧凑整数、日期时间和无穷标识数组进行 64 MiB 稳态扫描；本机预热后各负载约为 800、2100、490、560、820 MiB/s。

## 构建与验证

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure

# 吞吐基准
cmake -S . -B build -DTOML_STREAM_BUILD_BENCHMARK=ON
cmake --build build --target toml_stream_benchmark
./build/toml_stream_benchmark
```

消毒检查示例：

```sh
clang++ -std=c++20 -O1 -g -fsanitize=address,undefined \
  -Iinclude tests/test_toml_stream.cpp -o "$TMPDIR/toml_stream_san"
"$TMPDIR/toml_stream_san"
```

测试覆盖整文件/单字节/素数块切分一致性、所有切片边界、CRLF、复杂日期时间、正负无穷、五行尾引号、行内嵌套表、内存上限以及四类强制终止错误。
