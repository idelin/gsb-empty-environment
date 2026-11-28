# MPTCP v1 DSS 映射与多子流重组库

零外部依赖的 C++17 库，面向多路径代理网关/嵌入式数据平面，实现 RFC 8684 MPTCP v1
的 DSS（Data Sequence Signal）选项编解码、连接级 DSN 重组、发送端映射调度与重注入、
MP_PRIO 备份调度，以及 DSS 校验失败的单子流隔离。

公共头文件位于 `include/mptcp/`，统一入口为 `#include "mptcp/mptcp.hpp"`。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

库、测试和示例均使用以下严格参数构建：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

生成的静态库目标为 `mptcp::mptcp`，可通过 CMake `add_subdirectory` 或安装后的
`mptcpTargets.cmake` 使用。

## 模块

| 头文件 | 职责 |
| --- | --- |
| `mptcp/dss.hpp` | RFC 8684 DSS 选项编解码、16 位 DSS 校验和、映射结构 |
| `mptcp/control.hpp` | MP_PRIO / MP_FAIL 选项编解码 |
| `mptcp/reassembly.hpp` | 连接级 DSN 乱序重组、重叠字节一致性校验、DATA_FIN 虚拟字节 |
| `mptcp/receiver.hpp` | 每子流 SSN→DSN 解析、跨映射拆分、重注入去重、校验失败隔离 |
| `mptcp/sender.hpp` | 连接级发送窗口、多子流映射表、主/备调度、重注入、DATA_ACK 推进 |
| `mptcp/byte_view.hpp` | 零拷贝字节视图与 DSN 序列号比较 |

## DSS 线格式

`encode_dss()` / `decode_dss()` 实现完整选项（含 Kind、Length）：

```text
+--------+--------+--------+--------+
|Kind=30 | Length |Subtype |  flags |
|        |        |  0x2   |F m M a A|
+--------+--------+--------+--------+
| Data ACK (4 or 8 octets, if A)     |
+------------------------------------+
| DSN (4 or 8 octets, if M)          |
+------------------------------------+
| SSN (4 octets, if M)               |
+------------------------------------+
| Data-Level Length (2 octets)       |
| DSS Checksum (2 octets, optional)  |
+------------------------------------+
```

支持：

- 4/8 字节 DATA_ACK（`A`/`a`）与 4/8 字节 DSN（`M`/`m`）；
- 32 位 Subflow Sequence Number、16 位 Data-Level Length；
- `F` DATA_FIN：DATA_FIN 计入 Data-Level Length，但占用的是虚拟 DSN/SSN 位置；
- 可选 16 位 DSS 校验和；校验范围是“校验和置零后的完整 DSS 选项 + 被保护数据”，
  采用 TCP 风格 16 位反码和；
- 保留位往返保持，便于对原始选项做逐比特校验。

## 发送端

`Sender` 维护：

- 连接级发送窗口 `SenderConfig::send_window`；
- 全局 `(subflow_id, unwrapped_ssn) -> SentMapping` 映射表；
- 每个子流独立的 32 位 SSN 空间与拥塞窗口 `SubflowConfig::cwnd`；
- 已确认 DSN 区间集合，`data_ack()` 始终是**最小未确认 DSN**（即下一个期望 DSN）。

典型发送流程：

```cpp
#include "mptcp/mptcp.hpp"

mptcp::Sender sender(0);
sender.add_subflow({1, false, true, 256 * 1024, 1000});  // 主
sender.add_subflow({2, true,  true, 256 * 1024, 5000});  // 备份

auto accepted = sender.send(mptcp::view_of("hello mptcp"));
sender.finish();
auto segments = sender.schedule();  // 主可用时不会向备份分配新流量
```

每个 `SentSegment` 可直接转换为 DSS 选项：

```cpp
auto option = mptcp::dss_option_for_segment(segment, true, sender.data_ack(), true);
auto wire = mptcp::encode_dss(option);
```

### 重注入

`reinject(slow_id, dsn, length, target_id)` 将慢子流上未确认的 DSN 区间复制到健康子流：

- 原映射保留，新子流分配新的 SSN，但复用相同 DSN；
- 若区间部分已确认，只重注入仍未确认的子区间；
- 目标子流必须 active 且未隔离，并具有足够 cwnd；
- 接收端会把两个子流上的重注入视为同一 DSN 区间并去重。

`on_tcp_ack()` 可通过每个子流的 SSN→DSN 映射推进 DATA_ACK；`on_data_ack()` 可直接
接受对端 DATA_ACK（下一个期望 DSN），并同步释放子流 inflight。

## 接收端

`Receiver` 为每个子流维护独立的 `SSN -> DSN` 映射表，并支持：

- 一个 TCP 报文跨越多个 DSS 映射：按映射边界拆分 payload；
- 一个 DSS 映射覆盖多个 TCP 报文：后续无 DSS 的报文按已登记映射继续解析；
- 跨子流乱序：所有映射最终写入同一个 `Reassembler`；
- 重注入重叠：逐字节比较，内容一致则去重，不一致立即返回
  `ReassemblyInconsistentOverlap`；
- DATA_FIN：只作为一个虚拟 DSN 排队，只有全部前序 DSN 到齐后才交付 `data_fin`；
- DSS 校验失败：返回 `ChecksumFailure`、`mp_fail=true` 与当前 DATA_ACK，并按策略隔离
  子流（`ResetSubflow`）或标记普通 TCP 回退（`FallbackToRegularTcp`）。

```cpp
mptcp::Receiver receiver(0);
receiver.add_subflow(1);

mptcp::SubflowPacket packet{};
packet.subflow_id = 1;
packet.ssn = 1000;
packet.payload = mptcp::view_of("payload");
packet.options.push_back(mptcp::make_dss_mapping({0, 1000, 7, false}));

auto result = receiver.on_packet(packet);
// result.data 为新的连续连接级字节；result.data_ack 填入后续 DATA_ACK。
```

校验失败时可生成 MP_FAIL：

```cpp
auto wire = mptcp::encode_mp_fail({result.mp_fail_dsn});
```

## MP_PRIO

`Sender::set_subflow_backup(id, true/false)` 动态调整子流优先级。调度规则：

1. 只要存在可用的主（非备份）子流，新流量绝不分配给备份子流；
2. 主全部不可用（隔离、停用或 cwnd 耗尽）后才选择备份；
3. 同类子流之间轮转分配，避免单一子流饥饿。

`encode_mp_prio()` / `decode_mp_prio()` 提供 RFC 8684 v1 四字节 MP_PRIO 线格式。

## 内存模型与边界

- `Reassembler` 保留已接收字节，以便对迟到的重注入做逐字节一致性校验；它按连接
  生命周期使用，不跨连接复用。
- DSN 比较采用 64 位序列号算术；重组器内部使用相对于初始 DSN 的偏移，支持 64 位
  回绕测试。
- 子流 SSN 使用 32 位回绕解包为内部 64 位值。
- `max_segment_size` 自动限制在 65534 字节数据（附加 DATA_FIN 时 65535）。
- 本库不执行 TCP 握手/拥塞控制；它接收已由 TCP 栈确认的报文与 ACK，并输出需要发送
  的 MPTCP 选项和子流段。

## 验收覆盖

`tests/` 中的测试覆盖：

- DSS 4/8 字节字段、FIN、SSN、16 位长度、校验和与非法选项；
- 跨子流乱序重组；
- 单报文跨两个映射、单映射跨多个报文；
- 慢子流未确认区间重注入快子流、重叠 DSN 去重与不一致字节报错；
- DATA_FIN 虚拟字节在全部前序 DSN 到齐后才关闭连接；
- DSS 校验失败触发 MP_FAIL 与单子流隔离，其他子流继续工作；
- MP_PRIO 主子流优先、备份回退、cwnd 耗尽回退；
- 连接级发送窗口、部分 TCP ACK、DATA_ACK 推进、FIN-only 映射。
