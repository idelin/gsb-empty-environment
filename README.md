# MPTCP v1 (`RFC 8684`) DSS 与连接级重组

零外部依赖的 C++17 头文件库，用于用户态 MPTCP v1 协议栈：

- `RFC 8684` §3.3 DSS 原始 TCP 选项编解码，覆盖 `F`、`m`、`M`、`a`、`A`、32/64 位 DSN、32/64 位 Data ACK、SSN、Data-Level Length 与可选 16 位校验和。
- 每子流 DSS 映射区间管理与 32 位 SSN 回绕扩展。
- 全局 64 位 DSN 重组、跨子流重注入去重、冲突检测和连接级 Data ACK。
- 校验和失败后的 `MP_FAIL` + 故障子流关闭，或单子流无限映射回退。
- 连接级 `DATA_FIN` 精确占位与 `CLOSE_WAIT` 状态推进。
- `ADD_ADDR` / `REMOVE_ADDR` 编解码及 Address ID 生命周期表。
- 有界重组缓冲与映射历史裁剪，不依赖异常或第三方库。

## 构建

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

库目标为 `mptcp` / `mptcp::mptcp`（INTERFACE target）。所有使用方继承：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

头文件入口：

```cpp
#include "mptcp/mptcp.hpp"
```

## DSS 线格式

DSS 的 TCP option kind 为 `30`，subtype 位于 subtype 字节高 4 位，值为 `0x2`。标志字节按线格式排列：

| 标志 | 位值 | 含义 |
| --- | ---: | --- |
| `F` | `0x10` | DATA_FIN |
| `m` | `0x08` | DSN 使用 64 位（否则 32 位） |
| `M` | `0x04` | 携带 DSN/SSN/Data-Level Length 映射 |
| `a` | `0x02` | 携带 Data ACK |
| `A` | `0x01` | Data ACK 使用 64 位（否则 32 位） |

`DssOption::data_level_length` 是线格式的 16 位 Data-Level Length。若 `F=1`，该长度包含 1 字节 DATA_FIN，但不属于子流 SSN 空间；`mapped_payload_length()` 会自动扣除这一个字节。

`DssOption::infinite_mapping()` 表示 `M=1 && Data-Level Length=0`。此时 `receive()` 进入普通 TCP 无限映射模式，后续使用 `receive_infinite()` 按子流顺序推进。

## 快速使用

```cpp
#include "mptcp/mptcp.hpp"

mptcp::ReassemblyConfig config;
config.checksum_required = true;

mptcp::ConnectionReassembler connection(config, 0);
connection.add_subflow(1);

mptcp::rfc8684::DssOption dss;
dss.data_ack_present = true;
dss.data_ack = 0;
dss.data_sequence_present = true;
dss.data_sequence_64 = true;
dss.data_sequence_number = 0;
dss.subflow_sequence_number = 1000;
dss.data_level_length = 3;

const std::uint8_t payload[] = {'a', 'b', 'c'};
dss.checksum_present = true;
dss.checksum = mptcp::rfc8684::dss_checksum(
    dss.data_sequence_number,
    dss.subflow_sequence_number,
    dss.data_level_length,
    payload,
    sizeof(payload));

const auto encoded = mptcp::rfc8684::encode_dss(dss);
const auto decoded = mptcp::rfc8684::decode_dss(encoded.bytes);
auto result = connection.receive(1, decoded.option, payload, sizeof(payload));
```

`receive()` 接收的是已被 DSS 映射覆盖的 TCP payload。普通映射时，payload 字节数必须严格等于 `mapped_payload_length()`，否则返回 `payload_length_mismatch`。

## 重组与冲突规则

- 同一子流的 SSN 区间若与既有映射重叠，但重叠区间的 DSN 对应关系不同，立即返回 `mapping_conflict`，标记并重置该子流，不接收该段数据。
- 不同子流可把同一 DSN 区间重注入；重叠字节内容一致时只交付一次，不一致时返回 `data_conflict`。
- Data ACK 只随连续交付区间推进；乱序数据留在有界缓冲，缺口补齐后一次性交付。
- `DATA_FIN` 标记在 `DSN + Data-Level Length - 1`，只有 Data ACK 到达该 DSN 并吸收该 1 字节后才进入 `CLOSE_WAIT`。
- SSN 使用 64 位扩展值检测重叠，并按 32 位回绕选择最近 epoch；测试覆盖 `0xFFFFFFFE -> 0x00000002`。
- 缓冲、已交付历史与映射历史均可配置上限；超出 `max_buffered_bytes` 返回 `buffer_limit`。

## 校验和与回退

DSS 校验和按 RFC 1071 一补数和计算。伪首部为 16 字节：

```text
Data Sequence Number (8)
Subflow Sequence Number (4)
Data-Level Length    (2)
Zero padding         (2)
```

随后拼接该映射覆盖的 payload。校验和字段位于 DSS 末尾，存在性由选项长度推断。

校验失败时：

- 若仍有其他活跃子流：结果包含 `mp_fail=true`、`mp_fail_option`（64 位故障起始 DSN）及可直接发送的 `mp_fail_bytes`，故障子流被标记失败并关闭，其数据不进入全局缓冲。
- 若只剩该单子流，且故障映射从当前 Data ACK 开始：切换到无限映射，`entered_infinite_mapping=true`，按普通 TCP 继续交付后续数据。此处故障段本身按普通 TCP 接受并交付，这是回退到无 DSS 校验普通 TCP 的语义；`checksum_mismatch` 仍为 `true`。
- 单子流但偏移不匹配：返回 `checksum_failure`，重置该子流。

## 地址生命周期

`mptcp::AddressRegistry`（即 `mptcp::rfc8684::AddressRegistry`）按 local/remote 分别维护 Address ID 到 IPv4/IPv6 地址与可选端口：

- `add()`：新增、刷新或报告重复。
- `remove()`：按角色删除。
- `remove_by_id()`：跨角色删除并返回被删条目。

ID `0` 为初始子流隐式地址保留，不作为可新增的显式 Address ID。`encode_add_addr()` / `decode_add_addr()` 与 `encode_remove_addr()` / `decode_remove_addr()` 提供对应原始选项。

## 主要 API

- `mptcp::rfc8684::encode_dss` / `decode_dss`
- `mptcp::rfc8684::rfc1071_checksum` / `dss_checksum` / `dss_checksum_matches`
- `mptcp::rfc8684::encode_mp_fail` / `decode_mp_fail`
- `mptcp::ConnectionReassembler::{add_subflow, remove_subflow, receive, receive_infinite}`
- `mptcp::ReceiveResult`：交付字节、Data ACK、连接状态、MP_FAIL/回退/子流重置事件。
- `mptcp::AddressRegistry`

测试覆盖三子流乱序拼接、跨子流重注入去重、同子流冲突 DSS、校验失败 `MP_FAIL`、单子流无限映射回退、`DATA_FIN` 边界、SSN 回绕、地址 ID 生命周期和有界缓冲。
