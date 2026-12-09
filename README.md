# MCAP v0 流式解帧库

一个零第三方依赖、可嵌入 C++20 回放宿主的 MCAP 流式解码器。库按到达顺序消费任意分块字节，在记录边界、魔数、操作码、长度字段和未压缩 Chunk 内部记录边界处持续推进状态机，并通过回调派发：

- `Header`
- `Schema`
- `Channel`
- `Message`
- `Attachment`
- `Statistics` / `SummaryOffset`（统一进入 `on_summary`）
- `DataEnd` / `Footer` / Chunk 生命周期与未知扩展记录

支持标准 MCAP 操作码编号（`SummaryOffset=0x0E`、`DataEnd=0x0F`），并兼容部分早期描述中的 `DataEnd=0x10` 四字节布局。未知操作码严格按其 8 字节小端长度跳过，不会因扩展记录插入而失步。

## 流式与完整性语义

- 8 字节首尾魔数、1 字节操作码、8 字节小端记录长度均可跨任意 `feed()` 边界。
- 未压缩 Chunk 的载荷在消费内部记录时同步滚动 IEEE CRC32；Chunk 结束时核对 `uncompressed_crc`。
- Chunk 内 Schema/Channel 注册先进入 pending 表；内部长度边界、channel 引用和 CRC 全部成功后才合并到已提交注册表。CRC 失败会回滚该 Chunk 的 pending Schema/Channel。
- Chunk 内 Message 事件仍按到达顺序回调；宿主应以 `on_chunk_end` 作为该 Chunk 样本事务的提交点。解析器自身的已提交 channel/schema 状态不会被失败 Chunk 污染。
- 所有错误返回 `Status`，不依赖异常做控制流；`ErrorDetail` 提供绝对字节偏移、长度字段偏移、外层/内层操作码、期望值与实际值。
- 解析器不缓存整个文件或整个 Chunk 原始字节。跨包只保留极小前缀/固定字段重组状态；事件载荷向量复用容量，工作集与最大单条记录相关，而不是与归档总大小相关。

当前版本聚焦题目要求的未压缩 Chunk（`compression=""`、`"none"` 或 `"raw"`）。遇到 `lz4`/`zstd` Chunk 会返回 `UnsupportedCompression`，不会尝试外部库或不完整解压。

## 目录

- `include/mcap_stream/mcap_stream.hpp`：公共 API、事件结构、错误类型、`Parser`。
- `src/mcap_stream.cpp`：状态机、LE 解码、UTF-8 检查、CRC32、嵌套 Chunk 解析。
- `tests/mcap_fixture.hpp`：确定性 MCAP 构造器。
- `tests/test_mcap_stream.cpp`：功能与等价性/负向测试。
- `tests/fuzz_check.cpp`：确定性变异、单比特翻转和三种分块模式对照。
- `tests/fuzz_target.cpp`：可选 libFuzzer 入口。
- `tools/mcap_generate.cpp`：零依赖大型 MCAP 夹具生成器。
- `tools/mcap_bench.cpp`：单核吞吐与事件计数工具。
- `scripts/verify.sh`：Release、CTest、ASan/UBSan 和模糊检查一键验证。

## 构建与测试

要求支持 C++20 的编译器（已在 Apple Clang 21 / arm64 验证）和 CMake 3.16+。

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DMCAP_BUILD_LIBFUZZER=OFF
cmake --build build -j4
ctest --test-dir build --output-on-failure
./build/mcap_fuzz_check 20000
```

ASan + UBSan：

```sh
cmake -S . -B build-asan \
  -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer -g -O1" \
  -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined" \
  -DMCAP_BUILD_LIBFUZZER=OFF
cmake --build build-asan -j4
ASAN_OPTIONS=detect_leaks=0 \
UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
  ctest --test-dir build-asan --output-on-failure
ASAN_OPTIONS=detect_leaks=0 \
UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
  ./build-asan/mcap_fuzz_check 50000
```

Linux 上可移除 `ASAN_OPTIONS=detect_leaks=0` 以启用 LeakSanitizer。当前 Apple CommandLineTools 未附带 libFuzzer 运行时，因此默认关闭 `mcap_fuzz`；`mcap_fuzz_check` 已执行逐字节、随机分块、整文件三种模式和大规模变异。支持 compiler-rt fuzzer 的环境可配置 `-DMCAP_BUILD_LIBFUZZER=ON`。

一键执行上述普通与 sanitizer 验证：

```sh
./scripts/verify.sh
RUN_BENCH=1 BENCH_MIB=256 ./scripts/verify.sh
```

## 嵌入用法

```cpp
#include "mcap_stream/mcap_stream.hpp"

class ReplayHandler : public mcap_stream::EventHandler {
 public:
  void on_header(const mcap_stream::HeaderEvent& event) override {
    // event 引用仅在回调期间有效；需要长期保存请复制。
  }
  void on_message(const mcap_stream::MessageEvent& event) override {
    if (!event.inside_chunk || chunk_committed_) {
      // 派发训练样本。
    }
  }
  void on_chunk_end(const mcap_stream::ChunkEvent& event) override {
    chunk_committed_ = true;  // CRC 与内部结构均已通过。
  }
};

mcap_stream::Options options;  // 默认严格 UTF-8、要求结尾魔数。
ReplayHandler handler;
mcap_stream::Parser parser(handler, options);

while (true) {
  const auto n = receive_bytes(buffer, capacity);
  if (n == 0) break;
  const mcap_stream::Status status = parser.feed(buffer.data(), n);
  if (!status.ok()) {
    const auto& e = status.error();
    std::fprintf(stderr,
                 "MCAP error %s at offset=%llu record=0x%02X "
                 "inner=0x%02X: %s\n",
                 mcap_stream::error_kind_name(e.kind),
                 static_cast<unsigned long long>(e.offset), e.opcode,
                 e.inner_opcode, e.message.c_str());
    break;  // Parser 进入 failed 状态；应丢弃该流并重新建链/切片。
  }
}
parser.finish();
```

## 错误定位约定

| 故障 | `ErrorKind` | 主要偏移 | 类型字段 |
| --- | --- | --- | --- |
| 首尾魔数篡改 | `MagicMismatch` / `TrailingMagicMismatch` | 出错魔数字节绝对偏移 | `record_type="Magic"` / `"TrailingMagic"` |
| 外层长度算术溢出 | `RecordLengthOverflow` | 记录 opcode 偏移；`length_offset` 指向长度字段 | `opcode` |
| Chunk 声明尺寸不匹配 | `ChunkBounds` | Chunk opcode 偏移 | `opcode=Chunk(0x06)` |
| Chunk 内记录越过父载荷 | `InnerRecordOverflow` | 内层记录 opcode 偏移 | `opcode=Chunk`，`inner_opcode=内层操作码` |
| CRC32 失配 | `CrcMismatch` | Chunk opcode 偏移；`length_offset` 指向 CRC 字段 | `opcode=Chunk` |
| Message 引用未知 channel | `UnregisteredChannel` | Message/内层 Message opcode 偏移；`length_offset` 指向 channel_id | 外层或 `Chunk + inner_opcode=Message` |
| 截断/非法布局/UTF-8 | 对应 `TruncatedStream`、`RecordBodyTooShort`、`InvalidRecordLayout`、`InvalidUtf8` | 精确字段或记录偏移 | 相关 opcode |

## 吞吐与大容量验证

生成并解析 256 MiB 确定性归档：

```sh
./build/mcap_generate "$TMPDIR/mcap-256.mcap" --mib 256
./build/mcap_bench "$TMPDIR/mcap-256.mcap" 65536
./build/mcap_bench "$TMPDIR/mcap-256.mcap" --memory
```

本环境（Apple Clang 21、arm64、Release `-O3`）实测：

- 256 MiB、925,696 条 Message：64 KiB 流式约 `281–289 MB/s`，整段内存喂入约 `278–309 MB/s`。
- 2 GiB、7,380,992 条 Message：暖缓存重复流式约 `273–283 MB/s`；首次冷读约 `251–262 MB/s`。
- `mcap_bench` 在十进制吞吐低于 `250 MB/s` 时返回非零，可作为本机验收门禁。
- ASan+UBSan 下 `mcap_tests`、CTest、50,000 次结构化变异和 9,832 次单比特翻转全部通过，无 sanitizer 告警。

上述数值是当前容器/机器上的回归参考；不同 CPU、磁盘缓存和调度限制会影响冷读结果。库本身为单线程、无外部库、无整段归档缓存。
