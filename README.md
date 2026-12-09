# miniSEED 2.4 流式解码与校验组件

零第三方依赖、可嵌入的 C++20 miniSEED 2.4 连续波形流解码器。组件按字节片消费 FDSN SEED 2.4 miniSEED 归档，不要求先缓存整条记录或整个文件。

## 能力范围

- 记录长度：256、512、1024、2048、4096 字节，即指数 8..12；相邻记录可混合长度和大小端。
- 48 字节固定头：6 字节序列号、质量指示符 `D/R/Q/M`、台网/台站/位置/通道、10 字节 BTime、采样数、采样率因子/乘数、标志位、子块数、时间校正、数据偏移和首子块偏移。
- 控制子块链：完整解析 1000（编码、字序、记录长度幂）、1001（时标质量、微秒校正、帧数）和 100（双精度采样率）；安全跳过其他标准子块。
- 链校验：首偏移、链接字段、单调前进、越界、回溯、自环/成环和访问位图；同时兼容标准 SEED“子块长度”走链和部分数据流使用的“下一子块绝对偏移”链，也可通过 `mseed::Options::chain_mode` 强制模式。
- 波形编码：
  - `1`：有符号 16 位整数；
  - `3`：有符号 32 位整数；
  - `4`：IEEE-754 32 位浮点，输出提升为 `double`；
  - `5`：IEEE-754 64 位浮点；
  - `6`：Steim-1；
  - `7`：Steim-2，包含 `30/15/10` 位和 `6/5/4` 位全部合法二级子码。
- Steim 校验：按 64 字节帧解析 16 个 2 位控制字段；首帧使用 W1 前向积分常数和 W15 反向积分常数；差分使用二补码符号扩展，积分按 32 位无符号回绕定义，避免有符号溢出 UB。
- 事件回调：`onRecord`、`onBlockette`、`onWave`；波形事件携带全局输入字节偏移、记录偏移、样本基址、数量和回调期有效的采样指针。
- 致命错误：质量符、BTime、记录长度幂、缺失 1000、子块链、字序、未知编码、非法 Steim 子码、样本数不足/不一致、RIC 不符和截断均立即中止，并返回确定性的绝对字节偏移。

## 内存与执行模型

- `mseed::Decoder` 内含 4096 字节记录组装缓冲和固定采样批处理联合缓冲；本机 Clang 21 测得 `sizeof(mseed::Decoder) = 5320`。
- 解码器稳态路径不使用 `new/delete`、容器、字符串或动态数组；测试中的分配计数基准测得稳态 `operator new` 调用为 0。
- 解码器对象不是线程安全的；每个输入流/线程使用独立 `Decoder` 和 `EventSink` 即可。库本身没有可变全局状态。
- 回调中的采样指针只在 `onWave` 调用期间有效；宿主需要保留数据时应复制。

## 嵌入示例

```cpp
#include "miniseed/decoder.hpp"

class MySink : public mseed::EventSink {
public:
  void onRecord(const mseed::RecordInfo& record) noexcept override {
    // record.identity.station, record.time, record.sampleRate ...
  }

  void onBlockette(const mseed::BlocketteInfo& blockette) noexcept override {
    // blockette.type, encoding, wordOrder ...
  }

  void onWave(const mseed::WaveSlice& wave) noexcept override {
    if (wave.isDouble) {
      // wave.float64Samples[0..wave.sampleCount)
    } else {
      // wave.int32Samples[0..wave.sampleCount)
    }
  }
};

MySink sink;
mseed::Decoder decoder(sink);

std::uint8_t chunk[4096];
while (std::size_t n = read_input(chunk, sizeof(chunk))) {
  if (decoder.feed(chunk, n) != mseed::Status::Ok) {
    const auto& e = decoder.error();
    report_error(e.offset, mseed::errorCodeName(e.code), e.message);
    break;
  }
}

if (decoder.finish() != mseed::Status::Ok) {
  // TruncatedInput at the first missing byte offset.
}
```

`feed()` 可接受任意分片，包括每次 1 字节；解析结果和错误偏移只取决于完整字节流，不取决于分片边界。

## 构建与验证

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure

./build/mseed_dump --values input.mseed
./build/bench_steim
./build/fuzz_miniseed --iterations 20000
```

本交付已在当前环境验证：

- `test_miniseed`：整段、单字节、确定性素数分片三种喂入方式的事件序列、采样值和错误偏移完全等价；覆盖全部编码、混合端序/长度、标准/偏移链、100/1001/1000/500 子块、全部 Steim 位宽模式和指定畸形错误。
- `fuzz_miniseed`：20,000 个确定性随机/变异输入通过；另在 ASan+UBSan 下运行 5,000 例，无越界、未定义行为或分片错误差异。
- ThreadSanitizer 运行完整等价性验收通过；库没有可变全局状态，约定每个 `Decoder` 实例只由一个输入线程使用。
- 严格编译：核心库使用 `-Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Werror` 通过。
- `bench_steim`：4 GiB 混合 Steim-1/Steim-2 重复流在共享宿主负载下仍测得约 401 MB/s；128 MiB 短测约 0.7–1.17 GB/s（随宿主争用波动，非跨机器保证），稳态堆分配计数为 0。

## 错误偏移约定

- `Error::offset` 始终是相对于整个输入流起始的绝对字节偏移。
- 字段值非法时，偏移指向该字段首字节，例如质量符为记录起点 `+6`，BTime 小时为 `+24`，子块 1000 编码为其子块起点 `+4`。
- 链接字段非法时指向当前子块的链接 u16 首字节；目标越界/成环也保留可复现的链字段位置。
- 输入在记录中途结束时，`finish()` 报告实际 EOF 位置，即第一个缺失字节的绝对偏移。

## 目录

- `include/miniseed/decoder.hpp`：公共 C++20 API、事件结构和错误码。
- `src/decoder.cpp`：流式组装、头/子块校验、定宽解码和 Steim 解码。
- `tools/mseed_dump.cpp`：零依赖命令行 dump 工具。
- `tests/mseed_gen.hpp`：确定性 miniSEED/Steim 测试生成器。
- `tests/test_miniseed.cpp`：多目标等价性与畸形输入验收。
- `tests/fuzz_decoder.cpp`：确定性模糊/分片一致性测试。
- `tests/bench_steim.cpp`：吞吐与稳态堆分配基准。
- `tests/make_sample.cpp`：生成 CLI 冒烟样例的辅助程序。
