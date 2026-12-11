# bufr_stream

零外部依赖的 C++20 流式 WMO FM 94 BUFR（第四版）解码库。它按大端序增量消费连续报文流，支持任意字节粒度切分，并在结构错误后扫描后续 `BUFR` 起始标记恢复。

## 能力范围

- 解析第 0–5 段：`BUFR` 指示段、标识段、可选段、数据描述段、数据段和 `7777` 结束段。
- 按 BUFR 4 规范使用 24 位段长；校验段长之和、Section 0 总长、版本号和尾标记。
- 展开 `F=0` Table B、`F=2` Table C 操作符、`F=3` Table D 序列，以及 `F=1` 固定/延迟重复。
- 支持嵌套延迟重复；识别 `031000`（1 bit）、`031001`（8 bit）、`031002`（16 bit）重复因子。
- 支持 `201YYY` 位宽增量、`202YYY` 尺度增量和 `203YYY` 动态参考值；操作数按 `YYY-128` 的有符号增量解释，`201000/202000/203000` 取消当前修改。
- 精确解码未压缩位流和压缩列布局：`Min, Nbits(6), N 个增量`；支持全 1 缺测、全缺测列和常量列。
- 区分空流、零子集报文、截断流、版本不符、长度冲突、未定义描述符和尾标记缺失。
- 所有错误都带从零开始的绝对字节偏移；`DecodeError.expected_offset` 记录期望位置。
- 流式 API 不保存整条输入流；默认只重组当前报文，测试与基准进程峰值常驻内存约 2–9 MiB。

内置常用 Table B/D 种子条目；完整或本地表可通过 `bufr::TableRegistry::add_table_b()` 和 `add_table_d()` 注入。

## 构建

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

构建产物包括：

- `bufr_stream`：静态库，CMake 目标别名 `bufr::stream`。
- `bufr_selftest`：覆盖编码—解码、分片等价、压缩、嵌套重复、操作符和错误恢复。
- `bufr_bench`：吞吐与 RSS 基准。
- `bufr_quickstart`：读取文件并输出摘要的最小示例。

安装后可在其他 CMake 工程中使用：

```cmake
find_package(bufr_stream CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE bufr::stream)
```

在同一源码树中 `add_subdirectory(bufr_stream)` 时，也可直接链接 `bufr::stream`。

## 流式用法

```cpp
#include "bufr_stream/bufr.hpp"

bufr::TableRegistry tables;
bufr::CollectingSink sink;
bufr::StreamDecoder decoder(tables, sink);

for (const auto& chunk : incoming_chunks) {
    decoder.feed(std::span<const std::byte>(
        reinterpret_cast<const std::byte*>(chunk.data()), chunk.size()));
}

const bufr::StreamReport report = decoder.finish();
if (report.status == bufr::StreamReport::Status::Truncated) {
    // report.errors 中包含精确截断偏移
}

for (const bufr::Message& message : sink.messages) {
    for (const bufr::Subset& subset : message.subsets) {
        for (const bufr::Field& field : subset.fields) {
            if (field.missing) {
                // field.raw 为对应位宽的全 1 缺测标识
            } else {
                double physical_value = field.value;
            }
        }
    }
}
```

只处理完整字节缓冲时可直接使用：

```cpp
bufr::DecodeResult result = bufr::decode_all(input_bytes, tables);
```

自定义输出时继承 `bufr::EventSink`，实现 `message_start`、`field`、`message_end` 和 `error`。错误回调还会给出下一个候选 `BUFR` 标记的绝对恢复偏移。

## 分片一致性

`bufr_selftest` 对每条代表性报文执行：

- 1 到 48 字节的所有固定切分粒度；
- 32 组随机切分；
- 整段 `decode_all` 与分片 `StreamDecoder` 的规范化输出逐字段比较。

比较内容包括描述符、子集号、出现序号、位宽、尺度、参考值、原始整数、缺测标志、压缩标志、位偏移和物理值。

## 性能与内存验证

在当前 Apple Silicon / Clang 21、`-O3 -std=c++20` 环境中，`bufr_bench` 对 256 MiB 连续重复报文的记录为：

```bash
./build/bufr_bench --bytes 268435456 --chunk 65536
# decode_seconds≈0.754
# MB/s≈356
# messages=64574 fields=33061888 errors=0
# peak_rss_bytes≈2211840

./build/bufr_bench --bytes 268435456 --chunk 4096
# MB/s≈321
# peak_rss_bytes≈1998848
```

基准使用 8 个 64 位字段、每报文 64 个子集；`--realistic` 可切换为 `7,10,12,15,16,24,32,9` 位宽组合。宿主高负载时计时会有波动；库本身为单线程实现，不使用网络或第三方依赖。

## 错误偏移约定

所有偏移均相对于送入 `StreamDecoder` 的连续字节流，从 0 开始。例如：

- 版本字节位于报文标记偏移 `+7`；
- Section 0 总长字段位于标记偏移 `+4`；
- 未定义描述符偏移为该描述符第一个字节；
- 尾标记缺失偏移为 Section 4 结束后期望出现 `7777` 的位置；
- 截断错误的 `offset` 通常为已接收流末尾，`expected_offset` 给出声明长度或尾标记期望位置。

## 目录

- `include/bufr_stream/bufr.hpp`：公共 API 与数据模型。
- `src/parser.cpp`：六段校验、描述符树展开和未压缩/压缩解码。
- `src/bit_reader.hpp`：大端 MSB 位流读取器。
- `src/table_registry.cpp`：内置 Table B/D 与注册接口。
- `src/stream.cpp`：分块重组、错误恢复、收集器和规范化输出。
- `tests/bufr_selftest.cpp`：无外部测试框架的断言程序与 BUFR 构造器。
- `tools/bufr_bench.cpp`：吞吐和 RSS 基准。
- `examples/quickstart.cpp`：文件摘要示例。
- `cmake/bufr_streamConfig.cmake.in`：安装包配置模板。
