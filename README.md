# NVMe-oF/TCP 1.1 PDU Streaming Decoder

无外部依赖的 C++17 头文件库，用于内核旁路存储引擎接收路径中的
NVMe-oF/TCP PDU 重组、结构校验和 Castagnoli CRC32C 摘要校验。

## 构建与使用

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

库目标为 `nvme_tcp::pdu`，只需包含：

```cpp
#include "nvme_tcp/pdu_decoder.hpp"
```

所有代码均位于 `nvme_tcp` 命名空间。公共头文件不依赖系统网卡、DPDK 或
SPDK，编译选项固定为 `-std=c++17 -Wall -Wextra -Wconversion -Werror`
（GCC/Clang）。

## 接收模型

`nvme_tcp::Decoder::feed()` 接受任意长度、任意边界的字节片段，并在内部
保存不完整 PDU。一次 `feed()` 可处理半个 PDU、一个完整 PDU，或多个连续
PDU（TCP 粘包）。状态机阶段为：

1. 8 字节通用头：`PType`、`Flags`、`HLEN`、`PDO`、`PLEN`（小端）。
2. PDU 类型专有头，最多到 `HLEN`。
3. 可选 4 字节 `HDGST`。
4. 可选 PDO 填充（不参与任何摘要）。
5. 数据区，增量更新 CRC32C。
6. 可选 4 字节 `DDGST`。

每个完整 PDU 在校验通过后通过 `EventSink` 回调。数据 PDU 只有在以下检查
全部成功后才调用 `EventSink::on_data()`：

- 8 字节通用头和 `HLEN` 范围内专有头完整。
- 每类 PDU 的标志位合法，保留位必须为零。
- `HLEN >= 8`；数据 PDU 的 `HLEN >= 24`；`PLEN >= HLEN`。
- `PDO` 为 4 字节对齐；有数据时 `PDO >= HLEN + HDGST`。
- `PLEN` 足以容纳头部、摘要、填充和数据；数据 PDU 的 `data_length`
  与线上实际载荷长度一致。
- `HDGST`、`DDGST` 分别与 Castagnoli CRC32C 一致。
- 数据偏移位于目标传输范围内、不与已提交区间重叠，并且位于已收到的
  R2T 请求区间内。

`HDGST` 覆盖 `[0, HLEN)`，不包含摘要字段本身。`DDGST` 只覆盖
`[PDO, PLEN - 4)` 的实际载荷，不包含 PDO 填充和摘要字段。

## 传输跟踪

处理数据 PDU 或 R2T 前，应用需声明命令目标长度：

```cpp
nvme_tcp::Decoder decoder;
decoder.begin_transfer(command_id, total_bytes);
```

R2T 偏移必须单调递增且互不重叠，R2T 范围必须落在目标长度内。Data PDU
允许乱序到达，但偏移区间不得重叠；所有已提交字节数必须精确达到
`total_bytes`，且覆盖 `[0, total_bytes)` 后才触发
`on_transfer_complete()`。不会因为“收到的 PDU 数量”或“字节数够了但有
空洞”而提前完成。

`EventSink::on_data()` 是唯一的 scatter-gather 提交点。摘要错误、偏移
越界或重叠都不会触发该回调，因此已提交缓冲不会被坏 PDU 污染。回调中
的 `data` 和 `PduInfo::payload` 指针只在回调期间有效。

## 错误与 FATAL

`FeedResult::error` 使用 `nvme_tcp::ProtocolError` 区分保留位、长度、
PDO、摘要、越界、R2T 顺序、数据重叠等错误；`fatal_error_status()` 对
规范有定义的错误给出对应 Fatal Error Status。DDGST 没有专用 FES 值，
此时返回 `NoFatalStatus`，具体原因仍由 `ProtocolError` 保留。

结构性错误、摘要错误、偏移越界、重叠和传输长度错误都会令解码器进入
FATAL 态。进入 FATAL 后，后续 `feed()` 立即返回原错误、`consumed == 0`，
且不再产生任何回调。`reset()` 仅用于连接重建后彻底重置状态。
`EventSink` 回调不得重入同一个 `Decoder`；需要跨回调修改传输状态时，
应回到接收循环后再执行。

## 测试覆盖

`tests/pdu_decoder_test.cpp` 覆盖：

- CRC32C 标准向量及跨片段增量计算。
- 单字节分片下的 HDGST/DDGST 校验。
- 多 PDU 粘包及同一命令下的乱序数据。
- 保留标志位、保留字段、非法类型、`PLEN < HLEN`。
- PDO 非对齐、PDO 早于 `HLEN + HDGST`、载荷长度越界。
- PDO 填充字节不参与数据摘要。
- 头部和数据区 CRC 翻转。
- 数据偏移越界、重叠、相邻区间以及精确传输长度。
- R2T 偏移单调性、重叠和范围检查。
- FATAL 后拒绝后续输入且不提交数据。
