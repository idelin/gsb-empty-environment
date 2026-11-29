# Conntrack Gateway Library

零外部依赖的 C++17 有状态连接跟踪库。提供 IPv4/IPv6、TCP/UDP 双向五元组表、
SNAT/DNAT/Masquerade、TCP 窗口校验、分级超时、Expectation 与表满 Early Drop。

## 文件

- `include/conntrack/conntrack.hpp`：公共 API，也可通过 `include/conntrack.hpp` 引入。
- `src/conntrack.cpp`：实现，构建为静态库目标 `conntrack`。
- `tests/test_conntrack.cpp`：无第三方测试框架的单元测试，由 CTest 执行。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

库和测试均以 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译。

## 快速使用

```cpp
#include "conntrack/conntrack.hpp"

conntrack::ConntrackTable table;

conntrack::Packet packet;
packet.tuple.source = {*conntrack::IpAddress::parse("192.0.2.10"), 40000};
packet.tuple.destination = {*conntrack::IpAddress::parse("198.51.100.20"), 443};
packet.tuple.protocol = conntrack::TransportProtocol::TCP;
packet.tcp_flags = conntrack::tcp_flag::SYN;
packet.sequence = 1000;
packet.window = 65535;

const conntrack::NatRule snat = conntrack::NatRule::snat(
    *conntrack::IpAddress::parse("203.0.113.10"),
    conntrack::PortRange{40000, 40100});

const conntrack::ProcessResult result = table.process(packet, /* now_ms = */ 0, snat);
// result.translated.tuple 是完成 NAT 后应转发的报文元组。
// result.connection_id 可用于查询状态或 Expectation 关联。
```

时间统一为调用方提供的单调毫秒值。`process()`、`create_connection()` 和
`add_expectation()` 会先按该时间推进到期项；也可以周期性调用 `expire(now_ms)`。

## 关键语义

- 每条连接注册原始方向、NAT 后原始方向、NAT reply 方向以及 NAT 前 reply 方向四个别名，
  因此两侧流量都能命中同一连接。
- SNAT/Masquerade 源端口首先尝试原端口，冲突时在配置范围内按起始端口循环确定性探测。
  连接对象仍存在时，其占用端口不会被另一连接复用。
- TCP `window scale` 只从 SYN / SYN-ACK 选项学习。窗口比较使用 32 位序号偏序，
  可正确处理回绕；已建立连接中不精确匹配 `rcv_nxt` 的 RST 返回 `BLIND_RESET` 且不改变状态。
- `CLOSE_WAIT`、`FIN_WAIT_*`/`CLOSING`/`LAST_ACK`、`TIME_WAIT` 使用独立超时值。
- Expectation 默认单次消费，带独立 TTL，并记录 `master_connection_id`。支持源/目的端口通配。
- 表满时只会在 `SYN_SENT` 或 `TIME_WAIT` 条目中按 FIFO/LRU 驱逐；
  无可驱逐条目时返回 `TABLE_FULL`，`ESTABLISHED` 不会被 Early Drop 删除。

`ConntrackTable` 本身不内建锁；嵌入式环境可在外部串行化表操作。`find()` 返回的表内
裸指针在下一次插入、删除或过期后可能失效。
