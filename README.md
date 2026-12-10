# ETF 流式解析库（C++20）

面向 C++20 消息汇集节点的可嵌入 Erlang External Term Format（ETF，版本字节 `131`）
增量解析库。核心实现位于单头文件 `include/etf/stream.hpp`，不依赖第三方库，
不复制或缓存完整事件流。

## 能力范围

- 按任意字节边界多次调用 `feed()`；分片到达与一次性读取产生相同的逻辑事件序列、
  解码值和绝对字节偏移。
- 解析普通 ETF 文档流以及 `131 68 ...` 分布头：
  - `NumberOfAtomCacheRefs`、打包半字节标志、`NewCacheEntryFlag` 和 `SegmentIndex`；
  - 新旧原子缓存引用、内部槽位和新增原子名；
  - `ATOM_CACHE_REF (82)` 到当前分布头表的精确映射。
- 事件覆盖：
  - `SMALL_INTEGER_EXT`、`INTEGER_EXT`；
  - `SMALL_BIG_EXT`、`LARGE_BIG_EXT`，大数按小端数字块流式派发；
  - `FLOAT_EXT`（31 字节文本）和 `NEW_FLOAT_EXT`（8 字节 IEEE-754）；
  - `ATOM_EXT`、`SMALL_ATOM_EXT`、`ATOM_UTF8_EXT`、`SMALL_ATOM_UTF8_EXT`、
    `ATOM_CACHE_REF`；
  - `SMALL_TUPLE_EXT`、`LARGE_TUPLE_EXT`；
  - `LIST_EXT` 元素序列及必须解析的尾项，包括长度为 0 的列表；
  - `MAP_EXT` 交替键值和嵌套复杂键；
  - `BINARY_EXT` 数据块；
  - `BIT_BINARY_EXT` 原始字节块和 `1..8` 尾部有效位数；
  - `NIL_EXT`、`STRING_EXT`。
- 所有多字节整数按大端读取；位串尾位按 ETF 规则保留。
- 错误时进入失败状态并返回：
  - `ErrorCode` 错误类型；
  - `offset`：可用畸形字节的绝对偏移，或截断时的流末尾偏移；
  - 人类可读消息。
- 显式状态机和有界待解析区；大型二进制、位串和大数数字按输入块回调，
  不会为单个巨型负载分配与声明长度等大的缓冲区。

当前未实现 `COMPRESSED_EXT`、PID/Port/Reference/Fun 等非任务点名标签；
遇到这些标签会在标签偏移返回 `UnsupportedFeature`，不会跳过或越界。

## 目录

- `include/etf/stream.hpp`：公共 API 与全部解析状态机。
- `tests/test_stream.cpp`：零依赖测试、ETF 编码器、全切分/随机切分等价性和错误用例。
- `bench/bench_etf.cpp`：内存流式与文件解析基准。
- `CMakeLists.txt`：`etf_stream` 接口目标、`etf_tests` 和 `etf_bench`。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

严格 sanitizer 验证：

```sh
clang++ -std=c++20 -O1 -g -fsanitize=address,undefined \
  -fno-omit-frame-pointer -Wall -Wextra -Iinclude \
  tests/test_stream.cpp -o etf_tests_asan
./etf_tests_asan
```

## 基准

```sh
./build/etf_bench mem 2048 1024
./build/etf_bench generate bench.etf 256
./build/etf_bench parse bench.etf 64
```

在当前 Apple Silicon + Apple Clang 21 环境中，2 GiB 级合成混合流的结果约为
`650 MB/s`（十进制），`getrusage` 峰值驻留约数 MB；256 MiB 文件以 64 KiB
分片解析约为 `670 MB/s`。实际数字随宿主 CPU、编译器和回调工作量变化。

## 嵌入用法

```cpp
#include "etf/stream.hpp"

#include <cstdint>
#include <iostream>
#include <span>
#include <vector>

int main() {
    etf::StreamParser parser(
        [](const etf::Event& event) {
            switch (event.kind) {
            case etf::EventKind::Atom:
                std::cout << "atom @" << event.offset << ": " << event.text << '\n';
                break;
            case etf::EventKind::BinaryData:
                // event.data 仅在本次回调期间有效；需要保留请复制。
                break;
            default:
                break;
            }
        },
        etf::Options{
            etf::Framing::VersionedStream,
            4096,
            true,
            64 * 1024
        });

    std::vector<std::uint8_t> chunk(64 * 1024);
    while (true) {
        std::size_t n = 0; // 替换为宿主 IO 读到的字节数
        if (n == 0) break;
        auto feed = parser.feed(std::span<const std::uint8_t>(chunk.data(), n));
        if (!feed.ok) {
            const auto& error = parser.error();
            std::cerr << etf::error_code_name(error.code) << " at "
                      << error.offset << ": " << error.message << '\n';
            return 1;
        }
    }

    auto result = parser.finish();
    if (!result.ok) {
        std::cerr << etf::error_code_name(result.error.code) << " at "
                  << result.error.offset << '\n';
        return 1;
    }
}
```

也可以一次性解析完整缓冲区：

```cpp
auto result = etf::parse_bytes(data, [](const etf::Event&) {
    // 实时事件处理
});
```

## 事件生命周期与等价性

`Event::data` 和 `Event::text` 可能指向解析器内部待处理缓冲或当前输入分片，
只在回调调用期间有效。需要跨回调保存时，应复制字节，或在
`BinaryBegin/Data/End`、`BitBinaryBegin/Data/End`、
`BigIntegerBegin/Digits/End` 之间自行拼接负载。

`*Data` 事件的分片边界允许随输入到达边界变化；其 `offset/end_offset` 始终是
绝对字节区间。比较整段读取与任意切分结果时，应按 `Begin -> Data... -> End`
拼接负载后比较逻辑记录。仓库测试中的 `Trace` 展示了这一方式，并对每个小夹具
枚举全部二分位置、逐字节切分和多组随机切分。

## 错误定位约定

| 场景 | `ErrorCode` | `offset` |
| --- | --- | --- |
| 首字节不是 `131` | `UnsupportedVersion` | 版本字节偏移 |
| 声明字段或负载未到达 | `Truncated` | 已接收流末尾偏移 |
| 未知 ETF 标签 | `InvalidTag` | 标签字节偏移 |
| `ATOM_CACHE_REF` 索引不在当前分布头 | `UnknownAtomCacheReference` | 索引字节偏移 |
| 位串尾位数不在 `[1,8]` | `InvalidBitWidth` | `Bits` 字节偏移 |
| UTF-8 原子非法 | `InvalidAtomEncoding` | 首个非法 UTF-8 字节的绝对偏移 |
| 大数符号不是 `0/1` | `InvalidSign` | 符号字节偏移 |
| 嵌套超过 `max_depth` | `DepthLimit` | 容器标签偏移 |

解析失败后 `StreamParser` 进入永久失败状态；不会继续解释后续字节，也不会抛出
解析异常或发生越界访问。
