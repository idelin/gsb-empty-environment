# SDN Dataplane

零外部依赖的 C++17 IPv4 Geneve / Conntrack / NAT 数据面库。公开接口位于
`include/sdn/dataplane.hpp`，实现编译为静态库 `sdn_dataplane`，可直接嵌入虚拟交换机、
容器网络或用户态数据面。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

库和测试均以 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译。也可以不经过
CMake：

```sh
c++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude \
    src/dataplane.cpp tests/dataplane_test.cpp -o dataplane_test
./dataplane_test
```

安装后可通过导出的 `sdn::dataplane` CMake target 使用。

## Geneve（RFC 8926）

`decode_geneve()` 校验：

- 2 位版本号必须为 0；
- 6 位 `Opt Len` 以 4 字节为单位，选项区必须完整落在输入缓冲区；
- 每个 TLV 的 5 位长度、4 字节 padding 和选项区边界；
- 24 位 VNI 提取，以及 OAM / Critical 标志。

`GeneveOptionRegistry` 是显式注册表。已注册的 TLV 会被解码并保留原始字节；未注册的
TLV 若 `C=0` 被忽略，若 `C=1` 立即返回 `Status::UnknownCriticalOption`，并在
`GeneveDecodeResult::rejected_option` 中给出 class/type。编码器拒绝越界的 VNI、
超过 31 字节的 TLV 数据和超过 252 字节的选项区。

```cpp
sdn::GeneveOptionRegistry registry;
registry.allow(0x0108, 1);

auto decoded = sdn::decode_geneve(sdn::ByteView(wire), registry);
if (decoded.status != sdn::Status::Ok) {
    // UnknownCriticalOption: 丢弃隧道包
}
std::vector<std::uint8_t> encapsulated = decoded.packet.payload;
```

解封装后的 IPv4 载荷可直接交给连接跟踪：

```cpp
if (decoded.protocol_type == 0x0800) {
    table.process_packet(sdn::ByteView(decoded.packet.payload),
                         sdn::PacketDirection::FromExternal, forwarded);
}
```

## Conntrack 与 NAT

`ConntrackTable` 以 `PacketDirection::FromInternal / FromExternal` 标识物理入口，
`process_packet()` 在成功时返回 `Status::Ok` 并输出已改写的完整 IPv4 包。

每条连接保存两个真实端点和受保护侧的外部可见端点：

- `internal_endpoint`：受保护侧主机；
- `external_endpoint`：远端对端；
- `translated_local_endpoint`：SNAT 源、DNAT 服务地址，或无 NAT 时的内部端点。

SNAT 配置示例：

```cpp
sdn::ConntrackConfig config;
config.enable_snat = true;
config.snat_address = sdn::Ipv4Address::from_u32(0xcb007105); // 203.0.113.5
config.snat_port_min = 40000;
config.snat_port_max = 40100;
config.preserve_source_port = false; // 严格从端口池确定性分配

sdn::ConntrackTable table(config);
std::vector<std::uint8_t> translated;
auto result = table.process_packet(
    sdn::ByteView(ipv4_packet), sdn::PacketDirection::FromInternal, translated);
```

端口池按从小到大的空闲端口确定性分配；`preserve_source_port=true` 时优先保留源端口。
端口池耗尽返回 `Status::PortPoolExhausted`。

DNAT 使用精确匹配规则：

```cpp
sdn::DnatRule rule;
rule.protocol = sdn::TransportProtocol::Tcp;
rule.external_service = {{198, 51, 100, 10}, 8080};
rule.internal_destination = {{10, 0, 0, 5}, 80};
table.add_dnat_rule(rule);
```

外部进入、没有 Conntrack 条目且不匹配 DNAT 规则的 TCP/UDP 包返回
`Status::NoConnection`。连接表满时返回 `Status::CapacityExceeded`，不会覆盖已有连接。

### TCP 状态机与窗口

TCP 状态顺序为：

```text
SYN_SENT -> SYN_RECV -> ESTABLISHED -> FIN_WAIT -> TIME_WAIT -> CLOSED
```

外部发起的 DNAT 连接同样受支持：`internal_initiator` 标识发起方，状态标签相对发起方解释。
RST 使连接进入 `CLOSED`。

握手阶段解析双方 SYN 中的 TCP Window Scale 选项，并遵循 RFC 7323：只有双方都携带
WS 时才启用缩放；单边缺失时有效位移为 0。`ConntrackEntryInfo` 同时暴露原始位移、
是否出现以及 `wscale_negotiated`。

已建立连接的 `SEQ` 和 `ACK` 使用 32 位序号回绕安全的串行算术校验：发送序列必须位于
发送方向最高已见序号尾与对端最大通告接收窗口构成的窗口内；ACK 也必须落在反向已见
数据窗口内。越界伪造、过旧重传和回绕后的越界包返回 `Status::OutOfWindow`。

### ICMP Related Packet

`process_packet()` 接受 ICMPv4 Destination Unreachable（含 code 4 Fragmentation Needed）
和 Time Exceeded。解析外层 IPv4/ICMP 与内嵌 IPv4+TCP/UDP 五元组，匹配已有连接后：

- 按入口方向改写外层目的/源地址；
- 同步改写内嵌原始包的地址和端口；
- 使用 RFC 1624 增量更新内嵌 TCP/UDP 校验和（引用中保留该字段时）；
- 重算内嵌和外围 IPv4 校验和以及 ICMP 校验和；
- 保留 Fragmentation Needed 的 Next-Hop MTU。

成功结果标记 `related=true`，并只刷新关联连接的空闲超时，不改变 TCP 状态。

### 超时回收

虚拟时钟由 `set_time()` / `advance_time()` 驱动。不同状态使用独立超时：

- `tcp_syn_timeout_ms`：SYN_SENT / SYN_RECV；
- `tcp_established_timeout_ms`：ESTABLISHED；
- `tcp_fin_wait_timeout_ms`：FIN_WAIT；
- `tcp_time_wait_timeout_ms`：TIME_WAIT；
- `tcp_closed_timeout_ms`：CLOSED 最终回收；
- `udp_timeout_ms`：UDP。

`expire()` 回收过期连接；TIME_WAIT 先转为 CLOSED，再在 closed 超时后删除。`process_packet()`
在创建新连接前自动回收，容量压力下可提前清理 CLOSED 条目，但不会驱逐 SYN/ESTABLISHED
等仍在使用的条目。

## 边界与约束

- 输入为不带以太网头的原始 IPv4 包；IPv4/TCP/UDP 校验和必须有效。
- 不实现 IP 分片重组；TCP/UDP 分片和分片 ICMP 返回 `Status::FragmentedPacket`。
- DNAT 为精确协议/地址/端口规则，不支持通配端口或端口范围。
- SNAT 与 DNAT 可分别使用；同一连接同时配置双向 NAT 不在当前模型范围内。
- ICMP 引用若被截断到不包含 TCP/UDP 校验和字段，则只能改写五元组并重算 IPv4/ICMP
  校验和，不能修改不存在的内嵌传输层校验和。

## 文件

- `include/sdn/dataplane.hpp`：唯一公开头文件；
- `src/dataplane.cpp`：Geneve、IPv4/TCP/UDP、Conntrack/NAT、ICMP 与校验和实现；
- `tests/dataplane_test.cpp`：Critical/Non-Critical Geneve 选项、SNAT/DNAT、TCP 三次握手、
  Window Scale、32 位回绕、越界拦截、ICMP Frag-Needed/Time-Exceeded 联动和超时回收测试。
