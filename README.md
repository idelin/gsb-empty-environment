# wasm-stream-parser

纯 C++20 标准库实现的 WebAssembly MVP + Multi-Value 流式结构解析与校验组件。它面向网络分片场景：调用方可以按任意字节块反复 `feed`，解析器只保存跨分片的头部、LEB128 和当前节/条目状态，并增量产出事件与绝对字节边界。

## 严格校验

- 校验 8 字节魔数与版本头：`\0asm` + 小端版本 `1`。
- 校验节编号顺序：已知节 `1..11` 必须非递减；自定义节 `0` 可出现在任意位置并可重复。
- 拒绝重复的已知节。
- 拒绝无符号/有符号 LEB128 超长编码、非最短规范编码和目标宽度溢出。
- 校验节声明尺寸、名称长度、条目长度、代码体尺寸和数据长度不得越过当前节预算。
- 校验各 MVP 节的计数与条目边界；代码段指令载荷和数据段字节只按声明长度有界跳过，不缓存载荷。
- 对类型、值类型、limits flags、导入/导出 kind、mutability 和常量表达式操作码做结构检查；名称按 UTF-8 校验。

本组件提供二进制结构与边界校验，不执行完整 WebAssembly 类型检查或指令语义验证。Multi-Value 体现在函数类型可声明多个参数和多个结果。

## 事件模型

公共头文件：`include/wasm_stream/wasm_stream_parser.hpp`。

主要事件：

- `EventKind::ModuleHeader`：8 字节模块头完成。
- `EventKind::SectionHeader`：节 ID、节尺寸 LEB、载荷起点和节结束边界已确定。
- `EventKind::CustomName`：自定义节名称及名称字节边界。
- `EventKind::SectionCount`：节内声明条目数及其 LEB 边界。
- `EventKind::Entry`：一个已知节的声明条目头和完整字节边界。
- `EventKind::SectionEnd`：当前节恰好消费到声明边界。
- `EventKind::StreamEnd`：调用 `finish()` 且输入在完整节边界结束。

`EntryInfo` 携带各节需要的声明字段，例如：

- Type：`form`、参数类型向量、Multi-Value 结果类型向量。
- Import：模块名、字段名、kind、类型索引、表/内存 limits 或全局类型。
- Function：函数类型索引。
- Table/Memory：元素类型和 `min/max` limits。
- Global：值类型、可变性和常量表达式范围。
- Export：导出名、kind 和索引。
- Start：起始函数索引。
- Element：偏移表达式范围、元素索引计数和函数索引列表。
- Code：代码体起点、尺寸、本地声明组和完整 body 边界；指令字节不保存。
- Data：偏移表达式范围、数据长度和数据字节边界。

所有偏移均为拼接后字节流中的零基绝对偏移。`ParseError` 包含稳定的 `code`、`offset`、`end_offset` 和人类可读消息。对于已到达的非法字节/字段，偏移指向对应字节或字段起点；对于 EOF 截断，偏移指向可识别的未完成构造起点或当前流尾。

## 流式用法

```cpp
#include "wasm_stream/wasm_stream_parser.hpp"

using namespace wasm_stream;

WasmStreamParser parser;

while (auto chunk = receive_network_chunk()) {
    FeedResult result = parser.feed(chunk.data(), chunk.size());

    for (const Event& event : result.events) {
        handle_event(event);  // 可立即消费，无需缓存整个模块
    }

    if (result.error) {
        report_error(*result.error);
        break;
    }
}

FeedResult finished = parser.finish();
for (const Event& event : finished.events) {
    handle_event(event);
}
if (finished.error) {
    report_error(*finished.error);
}
```

也可以对已在内存中的完整字节使用便捷函数：

```cpp
ParseTrace trace = parse_wasm_stream(bytes);
if (trace.error) {
    // trace.error->offset 可直接用于分片重放或诊断
}
```

`feed(std::span<const std::uint8_t>)` 和 `feed(const void*, std::size_t)` 两种重载均可用。每次 `feed` 返回该次处理产生的事件批次；解析器不保存已返回的全部事件。

## 切分一致性

字节级状态机只依赖已按绝对顺序到达的字节，不依赖调用方分块大小。测试会对同一输入比较：

- 整块输入与所有固定块大小 `1..N`。
- 多种随机变长边界。
- 合法模块的每个前缀截断。
- 合法模块的单字节替换变异。
- 随机字节流。

这些运行产生的事件序列（包括 `sequence`、边界和解码值）以及 `ParseError` 代码与偏移完全一致。

## 构建与测试

要求支持 C++20 的编译器（已用 Apple Clang 21 和严格警告验证）。

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

命令行 dump 工具按固定缓冲区读取文件，也可强制每次只喂指定字节数：

```sh
./build/wasm_stream_dump --chunk=1 module.wasm
./build/wasm_stream_dump --chunk=4096 module.wasm
```

## 目录

- `include/wasm_stream/wasm_stream_parser.hpp`：公共事件、错误和解析器 API。
- `src/wasm_stream_parser.cpp`：LEB128、字节状态机、节遍历和边界校验实现。
- `tools/wasm_stream_dump.cpp`：流式事件文本输出工具。
- `tests/test_wasm_stream_parser.cpp`：无第三方依赖的构造夹具、错误矩阵和切分等价性测试。
