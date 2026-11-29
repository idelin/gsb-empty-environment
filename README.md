# NVMe/TCP 1.1 protocol core

一个可嵌入网络块存储引擎的 C++17、零外部依赖、header-only NVMe/TCP
协议实现。包含：

- Castagnoli CRC32C（多项式 `0x82F63B78`）。
- `ICReq`/`ICResp`、`CapsuleCmd`/`CapsuleResp`、`H2CData`/`C2HData`、
  `R2T`、`H2CTermReq`/`C2HTermReq` 的二进制编解码。
- 任意 TCP 拆包/粘包输入上的增量状态机，支持 1 字节喂入、半包缓存和
  跨 PDU 合并。
- `HDGST`/`DDGST` 校验、`PAD`/`PDO`/`PLEN` 合法性检查，以及错误时立即
  生成的 `TermReq`。
- `ICReq`/`ICResp` 能力协商、`MAXR2T + 1` 未完成 R2T 限额、`TTAG`
  匹配、`MAXH2CDATA` 切分、偏移重叠/越界检查。
- 乱序 `C2HData` 重组、`LAST_PDU | SUCCESS` 隐式完成、缺洞/重叠拦截。

公共入口是 `include/nvmetcp/nvmetcp.hpp`，同时提供
`include/nvmetcp.hpp` 和 `include/nvme_tcp.hpp` 两个转发头文件。

## Build and test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
```

测试目标使用 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译。
库本身是 `nvmetcp::nvmetcp` INTERFACE target，不需要链接额外库。

## Stream parsing

```cpp
#include <nvmetcp/nvmetcp.hpp>

nvmetcp::ParserConfig config;
config.header_digest = true;   // 协商结果
config.data_digest = true;
config.local_side = nvmetcp::LocalSide::Host;

nvmetcp::StreamParser parser(config);

auto events = parser.feed(tcp_bytes, tcp_length);
for (const auto& event : events) {
    if (event.kind == nvmetcp::ParseEvent::Kind::Pdu) {
        // event.pdu.header / event.pdu.data 已经是完整 PDU
        auto cmd = nvmetcp::decode_capsule_cmd(event.pdu);
    } else {
        // event.error.term_request 是可直接写回 TCP 的 TermReq PDU
        // event.error.status 是 FES 错误码
    }
}
```

解析器在 `PLEN`、`HLEN`、`PDO` 非法、未知 PDU 类型或摘要不匹配时立即
失败并进入终止态；后续 `feed()` 不再产生 PDU。`local_side` 决定生成
`H2CTermReq` 还是带 terminated PDU header 的 `C2HTermReq`。

`ParsedPdu` 保留原始 `hlen` 字节头、有效数据载荷以及 PDO 填充长度，方便
在协议层之上做零额外解析。CRC32C 使用小端序写入 PDU，计算范围分别是
完整 PDU 头（不含头摘要）和有效数据（不含 PAD/摘要）。

## Codec

每个 PDU 都有对称的 `encode_*` / `decode_*` 接口：

```cpp
nvmetcp::EncodingOptions options;
options.header_digest = true;
options.data_digest = true;
options.pdu_data_alignment = 8;

nvmetcp::CapsuleCmd capsule;
// capsule.command (64 bytes), capsule.in_capsule_data ...
std::vector<std::uint8_t> wire =
    nvmetcp::encode_capsule_cmd(capsule, options);
```

编码时自动计算 `HLEN`、`PDO`、`PLEN`、PAD、头摘要和数据摘要。无数据
PDU 使用 `PDO = 0`；有数据 PDU 的 `PDO` 按 4 字节（或配置的更高对齐）
对齐，并保证不小于 `HLEN + HDGST`。

## Connection negotiation

```cpp
nvmetcp::IcReq request{0, 0, nvmetcp::kDigestAll, 4}; // PFV=1.0, MAXR2T=4
nvmetcp::ControllerNegotiationConfig controller;
controller.max_h2c_data = 65536;

nvmetcp::IcResp response;
nvmetcp::NegotiatedParameters params;
nvmetcp::ProtocolError error;
if (!nvmetcp::negotiate(request, controller, response, &error, &params)) {
    // error.status / error.information
}
// 主机侧可用 validate_ic_resp() 校验控制器返回值和 MAXH2CDATA。
```

协商默认按规范要求 `MAXH2CDATA >= 4096` 且为 4 的倍数；测试或私有对端
可设置 `enforce_minimum_max_h2c_data = false`。

## R2T write flow

控制器侧：

```cpp
nvmetcp::WriteCommandConfig config;
config.cccid = 7;
config.total_length = 10000;
config.in_capsule_length = 0;
config.io_capsule_size = 8192;
config.max_h2c_data = 4096;
config.max_r2t = 1;                    // 最多 2 个未完成 R2T

nvmetcp::R2TController target(config);
nvmetcp::R2t r2t;
nvmetcp::FlowError err = target.issue_r2t(r2t); // 默认请求剩余全部数据
// 发送 encode_r2t(r2t) ...
```

主机侧：

```cpp
nvmetcp::HostWriteTransfer host(7, 10000, 4096, 1);
host.accept_r2t(r2t);

// 自动按 MAXH2CDATA 切分，data_seq 从 0 递增，最后一片置 LAST_PDU。
auto h2c_pdus = host.build_h2c_data(full_command_data);
for (const auto& pdu : h2c_pdus) {
    auto wire = nvmetcp::encode_h2c_data(pdu, options);
}
```

`R2TController::receive_h2c_data()` 校验 CCCID/TTAG、窗口范围、切片长度、
`data_seq`、重叠、洞和 `LAST_PDU`。R2T 并发数严格限制为
`MAXR2T + 1`，重复 TTAG、R2T 区间重叠或超越命令长度会返回相应
`FlowError`。

NVMe/TCP 的 data PDU 头最后一个 dword 是 reserved。为了满足流式切片的
顺序诊断需求，`H2CData::data_seq` 在本地状态机中严格递增，编码时默认写入
该 reserved dword；把 `EncodingOptions::encode_data_sequence` 设为
`false` 可保持 reserved 全零。

## C2HData reassembly

```cpp
nvmetcp::C2HDataAssembler assembler(cccid, read_length, ttag, true);

for (const auto& pdu : c2h_pdus) {   // 允许乱序到达
    nvmetcp::FlowError err = assembler.consume(pdu);
    if (err) {
        // err.status 可直接映射为 TermReq FES
    }
}

if (assembler.implicit_success()) {
    // 末片同时带 LAST_PDU | SUCCESS，不需要 CapsuleResp
} else if (assembler.data_complete()) {
    // 等待 CapsuleResp
}
```

`LAST_PDU | SUCCESS` 只有在累计有效字节精确等于请求长度、且不存在重叠或
空洞时才允许完成；否则立即返回 `DataOutOfRange`。

## Error mapping

| 条件 | `FatalErrorStatus` |
| --- | --- |
| 未知类型、非法 HLEN/PLEN、保留字段错误 | `InvalidPduHeader` |
| CCCID/TTAG/PDU 顺序错误 | `PduSequenceError` |
| HDGST 不匹配 | `HeaderDigestError` |
| PDO 越界、重叠、缺洞 | `DataOutOfRange` |
| MAXH2CDATA/MAXR2T/IOCCSZ 超限 | `DataLimitExceeded` / `R2tLimitExceeded` |
| 协商参数不支持 | `UnsupportedParameter` |
| DDGST 不匹配 | `InvalidDataDigest` |

`encode_error_term_request()` 可把任意 `ProtocolError` 转成可直接发送的
TermReq 字节流。

## Test coverage

`tests/test_nvmetcp.cpp` 覆盖：

- 标准 CRC32C 向量与增量计算。
- 全部 PDU 的编解码 round-trip、PAD/PDO 对齐和双摘要。
- 单字节喂入、半包边界、跨 PDU 粘包。
- 篡改 HDGST/DDGST 后生成并验证 `TermReq`。
- 非法长度/PDO/类型立即终止。
- `ICReq`/`ICResp` 协商成功与拒绝路径。
- 多轮 R2T、并发限额、TTAG 匹配、MAXH2CDATA 切分、重叠/越界。
- 乱序 C2HData 重组、隐式 `LAST_PDU|SUCCESS` 完成和缺洞/重叠拦截。
