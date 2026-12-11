# NITF 2.1 Streaming Decoder

纯 C++20 标准库实现的 NITF 2.1（MIL-STD-2500C / `NITF02.10`）流式结构解码器。
CMake 构建，零第三方依赖；面向数十 GiB 级连续归档流，只缓冲有界定长头和单个
64 KiB 数据块，不把影像、图形、文本、DES/RES 载荷或整个文件读入内存。

## 能力

- 增量 `feed()` 任意大小、任意边界的字节分片；同一逻辑文件在 1 字节分片与整段
  输入下产生相同的高层事件序列和确定性数据块边界。
- 解析文件头及五类段目录：
  - Image：`LISH` 6 + `LI` 10。
  - Graphic：`LSSH` 4 + `LSH` 6。
  - `NUMX` 保留计数 3。
  - Text：`LSTT` 4 + `LTT` 5。
  - Data Extension：`LSDES` 4 + `LDES` 9。
  - Reserved Extension：`LRES` 4 + `LRE` 7。
- 抽取文件头 `UDHD`/`XHD`、影像 `UDID`/`IXSHD`、图形 `SXSHD`、文本 `TXSHD`
  中的 TRE TLV：6 字节标签、5 字节 `CEL`、原始载荷和全部绝对字节偏移。
- 流式解析 `DESID=TRE_OVERFLOW` 的 DES 数据中的嵌套 TRE；TRE 载荷按记录边界
  缓冲，DES 本体仍按固定块透传。
- 影像和扩展段数据通过 `Data` 事件分块回调；默认块大小 64 KiB，块边界只依赖
  段内偏移，不依赖输入分片。
- 区分：
  - 空流：`FinishOutcome::Empty`。
  - 合法但 `NUMI=0`：`FinishOutcome::ZeroImage`（即使含其他段）。
  - EOF 前声明结构未完成：`FinishOutcome::Truncated`。
  - 非法版本/魔数、非数字定长域、`FL` 与 `HL + Σ(子头+数据长度)` 冲突、
    TRE `CEL` 越界、段标记错误：带精确偏移的 `Error` 事件。
- 致命结构错误后进入重同步，搜索后续合法 `NITF02.10` 文件头并发出
  `Recovery`/`DocumentStart`；也支持一个流中连续拼接多个 NITF 文档。

## 构建与测试

要求 C++20 编译器和 CMake 3.20+。

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

目标：

- `nitf_stream`：静态库和公共头 `include/nitf/decoder.hpp`。
- `nitf_tests`：合成 NITF 构造器、五类段、TRE、错误偏移、恢复、截断和
  1/2/3/7/16/64/4096/100000 字节分片及 256 组随机分片等价测试。
- `nitf_dump`：文件或标准输入的人类可读事件流，或 `--json` JSONL。
- `nitf_bench`：不落地 GB 级数据的流式吞吐与 RSS 基准。
- `nitf_make_sample`：生成包含五类段和多个 TRE 的小型样例。

Sanitizer 验证：

```sh
cmake -S . -B build-asan \
  -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_FLAGS='-fsanitize=address,undefined -fno-omit-frame-pointer -g' \
  -DCMAKE_EXE_LINKER_FLAGS='-fsanitize=address,undefined'
cmake --build build-asan --target nitf_tests -j
./build-asan/nitf_tests
```

## 库用法

```cpp
#include <nitf/decoder.hpp>

#include <vector>

int main() {
    nitf::Decoder decoder(
        [](const nitf::Event& event) {
            switch (event.kind) {
            case nitf::EventKind::FileHeader:
                // event.file_header.version / counts / lengths
                break;
            case nitf::EventKind::Tre:
                // event.tre.tag, event.tre.length, event.tre.payload
                // payload span 仅在回调期间有效；需要保留请立即复制。
                break;
            case nitf::EventKind::Data:
                // event.data.bytes 是当前确定性数据块；可直接写下游。
                break;
            case nitf::EventKind::Error:
                // event.error.offset 是精确字节偏移。
                break;
            default:
                break;
            }
        },
        nitf::Options{});

    std::vector<std::byte> chunk(1 << 20);
    while (input.read(reinterpret_cast<char*>(chunk.data()), chunk.size())) {
        decoder.feed(std::span<const std::byte>(chunk.data(), input.gcount()));
    }

    const nitf::DecodeStats stats = decoder.finish();
    return stats.outcome == nitf::FinishOutcome::Complete ||
                   stats.outcome == nitf::FinishOutcome::ZeroImage
               ? 0
               : 1;
}
```

`Options::data_block_size` 控制逻辑数据块大小（内部限制到 1 MiB 以内）；
`Options::max_header_bytes` 限制有界头装配上限；
`Options::resync_after_error` 可关闭错误后的自动重同步。

## 命令行

```sh
./build/nitf_make_sample build/sample.ntf
./build/nitf_dump build/sample.ntf
./build/nitf_dump --json build/sample.ntf > events.jsonl
cat archive.ntf | ./build/nitf_dump - --json
./build/nitf_bench --bytes 1073741824 --chunk-size 1048576
```

JSONL 中 TRE 事件包含 `tag`、`location`、绝对偏移、长度和 `payload_hex`；
Data 事件只输出块偏移与长度，避免把数十 GiB 载荷写入 JSON。

## 已验证指标

在 Apple arm64、Apple clang 21、Release 构建的本机环境中：

- `nitf_tests` 全部通过；AddressSanitizer + UndefinedBehaviorSanitizer 无报告。
- 1 GiB 合成影像流基准（接收端逐字节校验和）约 `13.0 GiB/s`；
  4 GiB 约 `13.0 GiB/s`，显著高于 `380 MB/s` 目标。
- `nitf_bench` 进程 `getrusage().ru_maxrss` 峰值约 `2.45 MiB`，低于
  `16 MiB` 常驻内存预算。
- 随机/固定分片测试比较完整录制事件序列，而不只是拼接后的载荷哈希。

这些数字来自当前容器和合成零模式流；实际磁盘 I/O、回调复杂度和 TRE 数量会
影响端到端速率，但解析器自身没有整卷缓存或逐字节扫描影像像素的开销。

## 范围说明

本库是结构与元数据解码器，不负责 NITF 影像压缩解码（如 JPEG/JPEG 2000）；
压缩或未压缩影像数据均作为原始字节块透传。TRE 的业务字段语义由注册标准和
上层应用解释，库负责准确边界、标识、长度和原始载荷。
