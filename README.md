# sFlow v5 流式解码库

纯标准库 C++20 实现的 sFlow v5 二进制流式解码器，无第三方依赖。解码器面向连续封装、任意分片的采样流，按完整 sFlow 报文交付回调，并在畸形报文之后搜索下一个合法报文头继续解码。

## 构建与验证

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/sflow_decoder_benchmark --assert
```

CMake 目标：

- `sflow::decoder`：静态解码库。
- `sflow_decoder_tests`：无第三方测试框架的解码与分片测试。
- `sflow_decoder_benchmark`：吞吐基准；`--assert` 要求达到 400 MiB/s。

## API

```cpp
#include "sflow/decoder.hpp"

sflow::Decoder decoder;
decoder.set_datagram_handler([](const sflow::Datagram& datagram) {
  for (const sflow::Sample& sample : datagram.samples) {
    if (const auto* flow = std::get_if<sflow::FlowSample>(&sample.body)) {
      // flow->records ...
    }
  }
});
decoder.set_error_handler([](const sflow::DecodeError& error) {
  // error.code, error.offset, error.datagram_offset ...
});

decoder.feed(first_fragment);
decoder.feed(second_fragment);
const sflow::FinishResult result = decoder.finish();
```

`feed()` 可接受任意长度和任意切分位置，包括空分片。所有回调中的 `std::span`（原始包头、未知样本/记录）只在本次回调期间有效；需要跨回调保存时应复制数据。

每个 `Datagram`、`Sample`、`Record` 都带声明长度与绝对流偏移。`Sample::body_offset` 指向采样体首字节。

## 支持的格式

- 报文头：版本 5、IPv4 4 字节代理地址、IPv6 16 字节代理地址、子代理号、序列号、运行时间、采样数。
- 采样类型：流采样、扩展流采样、计数器采样、扩展计数器采样。
- 标签：20 位企业号 + 12 位格式号。
- 流记录：原始包头、以太网帧（标准 24 字节 MAC 槽位布局，并兼容紧凑 20 字节布局）、IPv4、IPv6。
- 计数器记录：通用接口计数、以太网接口计数。
- 其他企业私有或未知格式：按声明长度和 4 字节边界精确跳过，并通过 `UnknownRecord` / `UnknownSample` 暴露原始数据。

原始包头记录同时接受两种常见长度写法：记录长度仅含头数据，或已包含记录内部对齐字节。

## 错误与恢复

`DecodeError::offset` 是输入流中的绝对字节偏移。非法版本指向版本字段；非法地址族指向地址族字段；子记录越界指向记录长度字段；填充错误指向第一个非零填充字节；截断错误指向第一个缺失字节。`datagram_offset`、`sample_index`、`record_index` 用于定位所属报文和层级。

错误码包括：

- `invalid_version`
- `invalid_address_family`
- `truncated_header`
- `truncated_sample`
- `record_overrun`
- `sample_length_mismatch`
- `record_length_mismatch`
- `invalid_padding`
- `limit_exceeded`

结构错误发生后，解码器从当前报文起点之后搜索下一个同时具备合法版本、地址族和完整报文头的偏移，随后重新同步；已丢弃字节计入 `DecoderStats::bytes_discarded`，成功重同步计入 `recoveries`。

默认校验填充字节为零。若上游设备会发送非零但可忽略的填充，可设置 `DecoderConfig::validate_padding = false`；长度和 4 字节边界检查仍然生效。

## 流结束语义

- 空流：从未收到任何字节，`FinishResult::empty_stream == true`。
- 零采样报文：报文头合法且采样数为零，会正常触发一次 `Datagram` 回调，`samples` 为空。
- 截断流：结束时仍有未完成的报文头或采样体，`FinishResult::truncated == true`，并产生 `truncated_header` 或 `truncated_sample`。

`finish()` 之后不能继续 `feed()`；可调用 `reset()` 开始新流。

## 内存与吞吐

解码器只保留一个未完成报文及其解析结果，不缓存完整输入流。默认限制为：

- 单报文最多 1 MiB（可按部署需要调整）；
- 每报文最多 16384 个采样；
- 每报文最多 16384 条子记录。

可通过 `DecoderConfig` 下调限制。上述上限下，内部缓冲和物化元数据远低于 16 MiB；超出限制会报告 `limit_exceeded` 并继续重同步。

在本机 Release 构建、包含流采样、原始包头、以太网帧、私有扩展和接口计数的混合报文上，基准约 1.3–1.9 GiB/s，明显高于 400 MiB/s 目标。
