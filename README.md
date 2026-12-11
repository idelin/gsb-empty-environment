# mtfin

零外部依赖的 C++20 ISO 15022（SWIFT MT FIN）增量解析库，面向跨境清算对账、证券托管审计等高吞吐网关场景。

## 特性

- 增量处理任意字节分片，跨分片的 `{1:` 头、字段、续行、`-}` 定界符和 `16R/16S` 序列均不会丢失上下文。
- 解码块 1/2/3/4/5；块 4 输出标签、限定符、完整值和 `//` 子域。
- 续行以单个 `\n` 连接；同时接受 LF、CRLF，以及紧邻下一块的 `-}{5:...}`。
- 维护嵌套 `16R/16S` 栈，要求标识符精确匹配，默认最大深度 64。
- 块 5 存在时要求 `{CHK:...}`，并校验 12 位十六进制格式；块 3/5 本身是可选的。
- 所有错误报告输入流中的 0 基字节偏移。致命错误后扫描下一个 `{1:` 并恢复。
- 同步零拷贝事件视图；`CollectingHandler` 提供拥有型结果，便于离线审计。
- 解析器工作缓冲有上限，不随输入流总长度增长。

## 构建

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

作为子项目集成：

```cmake
add_subdirectory(path/to/mtfin)
target_link_libraries(your_target PRIVATE mtfin::mtfin)
```

安装后也可使用：

```cmake
find_package(mtfin 1 CONFIG REQUIRED)
target_link_libraries(your_target PRIVATE mtfin::mtfin)
```

## 快速使用

```cpp
#include <mtfin/parser.hpp>

#include <string_view>

struct AuditHandler final : mtfin::Handler {
    void on_event(const mtfin::Event& event) override {
        switch (event.kind) {
            case mtfin::EventKind::field:
                // event.offset/tag/qualifier/value/subfields 在回调期间有效。
                break;
            case mtfin::EventKind::sequence_begin:
            case mtfin::EventKind::sequence_end:
                // event.value 是 16R/16S 标识符。
                break;
            case mtfin::EventKind::error:
                // event.error 与 event.offset 给出精确错误位置。
                break;
            case mtfin::EventKind::stream_end:
                // event.stream_status 区分空流、完整、缺块、截断、恢复和无效。
                break;
            default:
                break;
        }
    }
};

void consume(std::string_view chunk, AuditHandler& handler) {
    static mtfin::Parser parser(handler);
    parser.feed(chunk);  // 可分片重复调用
    // 输入流结束时调用 parser.finish();
}
```

一次性解析：

```cpp
mtfin::ParseResult result = mtfin::parse(bytes);
for (const mtfin::OwnedMessage& message : result.messages) {
    for (const mtfin::OwnedField& field : message.fields) {
        // field.tag, field.qualifier, field.value, field.subfields
    }
}
```

`Event` 中的 `string_view` 和 `subfields` 只在同步回调期间保证有效；需要跨回调保存时自行复制，或使用 `mtfin::CollectingHandler` / `mtfin::parse`。

## 解析规则

- 块标签字段：`:NN:` 或 `:NNA:`，限定符写法为 `:95P::SELL//data`，限定符为 1–4 位大写字母或数字。
- 子域：字段值中的 `//` 分隔符全部切分；空值仍产生一个空子域。
- 块 4 结束：`-}` 位于行首（允许前导空白）或位于行尾；允许 `-}{5:...}` 直接衔接。
- 块 4 字段允许跨行，连续文本行以 `\n` 拼接。
- 必选块为 1、2、4；块 3、5 可选，消息结束事件通过 `flags` 明确报告实际出现的块。
- 块 5 的 `CHK` 只做标签存在性、唯一性、长度和十六进制字符校验，不重新计算 SWIFT CRC/校验和。
- `strict_block_order=true`（默认）拒绝重复、乱序块；可关闭以做更宽松的审计采集。

## 状态语义

`StreamStatus`：

- `empty`：仅空白或空输入。
- `complete`：至少一条消息，且所有消息在干净边界结束并含必选块。
- `incomplete`：块结构在干净边界结束，但消息缺少必选块。
- `truncated`：EOF 出现在头块、块 4 或字段内部。
- `recovered`：发生过错误，但后续合法块 1 已成功解析出完整消息。
- `invalid`：发生过错误，且结束时没有成功恢复的完整消息。

`MessageStatus` 区分 `complete`、`missing_required_blocks` 和 `aborted`。致命错误会先发出 `Error`，再以 `aborted` 结束当前消息，随后进入恢复扫描。

错误偏移是触发字节的位置；EOF 截断使用输入长度（即最后一个字节之后的位置）。例如非法块号 `{9:` 的偏移指向 `9`，未闭合 `16R` 的偏移指向检测到问题的 `-}`。

## 资源与性能

默认上限：

- 头块：1 MiB
- 单个字段：4 MiB
- 单行：4 MiB
- 序列深度：64

这些值可在 `mtfin::Options` 调整；超限会报告 `resource_limit` 并恢复。流式解析不缓存整条输入流。

本机 Release 基准（Apple Silicon，单核，1 GiB 输入，逐事件计数回调）：

```text
bytes=1073594368 events=93356033 status=complete
seconds=3.087 MiB/s=331.716 MB/s=347.830
cpu_seconds=2.911 cpu_MB/s=368.844 peak_rss=2555904
```

`cpu_MB/s` 使用进程 CPU 时间计算，适合比较单核解析吞吐。墙钟值会受宿主机调度和降频影响。

复现：

```sh
./build/mtfin_bench 1024
```

吞吐取决于 CPU、编译器和回调成本；仓库测试覆盖逐字节分片、所有单点二分片、CRLF、跨块、错误恢复和精确偏移。

## 示例

从文件或 stdin 输出 NDJSON 事件：

```sh
./build/mtfin_dump message.mt
cat message.mt | ./build/mtfin_dump
```
