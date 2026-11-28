# RFC 5880 BFD C++17 Header Library

零外部依赖、可嵌入的 Bidirectional Forwarding Detection（BFD）头文件库。
实现 RFC 5880 控制报文编解码、四态会话机、`Poll/Final` 参数重协商、
Asynchronous/Demand 模式、确定性发送抖动和 Discriminator 多路分发。

主头文件：

- `include/bfd/bfd.hpp`
- 兼容入口：`include/bfd.hpp`、根目录 `bfd.hpp`

仅依赖 C++17 标准库，不使用线程、socket、系统时钟或第三方加密库。
会话引擎由调用方驱动虚拟或真实微秒时标。

## 报文编解码

`bfd::Packet` 严格对应 24 字节 Mandatory Section：

| 字节 | 字段 |
|---|---|
| 0 | Version (3) + Diagnostic (5) |
| 1 | State (2) + P + F + C + A + D + M |
| 2 | Detect Mult |
| 3 | Length |
| 4..7 | My Discriminator |
| 8..11 | Your Discriminator |
| 12..15 | Desired Min TX Interval |
| 16..19 | Required Min RX Interval |
| 20..23 | Required Min Echo RX Interval |

若 `A=1`，其后是可选 Authentication Section。已实现的结构校验包括：

- `Length` 必须等于实际报文长度。
- `Auth Type`、`Auth Len` 和认证数据长度必须一致。
- Simple Password 的认证段为 `3 + 1..16` 字节。
- Keyed/Meticulous Keyed MD5 为 24 字节，SHA-1 为 28 字节。
- MD5/SHA-1 的 Reserved 字段必须为零。

所有整数均按网络字节序编码。认证摘要本身不在本库计算或验证，认证字段按
占位数据原样携带。

```cpp
#include "bfd/bfd.hpp"

bfd::Packet packet;
packet.state = bfd::State::Up;
packet.demand = true;
packet.detect_mult = 3;
packet.my_discriminator = 0x10203040;
packet.your_discriminator = 0x50607080;
packet.desired_min_tx_interval = 50'000;  // 50 ms
packet.required_min_rx_interval = 50'000;

std::vector<std::uint8_t> wire = packet.encode();
bfd::CodecError error = bfd::CodecError::None;
std::optional<bfd::Packet> decoded =
    bfd::decode(wire.data(), wire.size(), &error);
```

## 会话引擎

`bfd::Session` 使用调用方提供的时间轴：

1. `start(now)` 启动会话，`tick(now)` 产生到期的发送报文。
2. `receive(packet, now)` 处理入包并返回需要立即发送的响应；`on_packet`
   是只返回响应报文的便捷入口。
3. 参数变化通过 `set_desired_min_tx_interval`、
   `set_required_min_rx_interval` 等方法设置，再调用 `tick(now)` 发出
   `P=1` 报文。
4. `next_deadline()` 可交给事件循环，用于安排下一次 `tick`。

四态迁移遵循 RFC 5880 §6.8.1，包括关键的防误恢复规则：

- `Down + peer Down -> Init`
- `Down + peer Init -> Up`
- `Down + peer Up -> Down`
- `Up + peer Down -> Down`
- 非 AdminDown 本端收到 peer `AdminDown`：进入 `Down`，诊断码置为
  `Neighbor Signaled Session Down`，不会自行重启；只有对端重新发出
  `Down`/`Init` 后才走正常握手。

本端 `AdminDown` 会屏蔽状态迁移并禁止检测计时，恢复时必须显式
`resume(now)`。

## P/F 重协商

在 `Up` 态修改间隔会启动 Poll Sequence，但实际计时器的切换方向不同：

| 本地参数变化 | 生效方式 |
|---|---|
| `Desired Min TX` 变大（发送变慢） | 继续使用旧发送周期，收到 `F=1` 后放慢 |
| `Desired Min TX` 变小（发送变快） | 立即使用更快的发送周期 |
| `Required Min RX` 变小（检测变快） | 继续使用旧检测超时，收到 `F=1` 后缩短 |
| `Required Min RX` 变大（检测变慢） | 立即使用更长检测超时 |

新参数从第一个 `P=1` 报文起就对外通告，但对端发回 `F=1` 前，本端仍使用
不会造成假阳性断链的旧计时器。收到对端 `P=1` 时会立即回送带 `F=1` 的报文。

## Demand 与抖动

- Asynchronous 模式按协商间隔周期发送。
- Demand 模式仅在双方均置 `D=1` 后生效；生效后停止周期发送，收到 `P=1`
  时立即回 `F=1`，`request_poll(now)` 可主动发起查询；查询在检测时间内没有
  收到 `F=1` 时按 `Control Detection Time Expired` 转为 `Down`。
- 周期发送间隔在 `75%..100%` 范围内抖动；`Detect Mult == 1` 时为
  `75%..90%`。
- `SessionConfig::jitter` 可注入返回 `[0,1)` 的函数；未注入时使用
  可重置种子的 `DeterministicJitterSource`。

## Demultiplexer 与 Engine

`bfd::Demultiplexer` 按 `Your Discriminator` 直接定位会话；当该字段为 0
时，仅使用 `(source address, source port, destination address,
destination port)` 四元组匹配首包。`bfd::Engine` 负责会话所有权、注册、
调度和分发。

```cpp
bfd::Engine engine;
bfd::SessionConfig config;
config.local_discriminator = 100;
config.local_endpoint = {"192.0.2.1", 3784};
config.remote_endpoint = {"192.0.2.2", 3784};
bfd::Session& session = engine.add_session(config);

session.start(0);
auto outgoing = engine.tick_all(0);
auto delivery = engine.dispatch(remote_packet, source, destination, 1000);
```

## 构建与测试

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

测试目标使用 `-std=c++17 -Wall -Wextra -Wconversion -Werror`，覆盖：

- 24 字节头部、网络字节序、Length、可选认证段的编解码与错误拒绝。
- 四态机、重启后 `Down + Up` 防误升及 `AdminDown` 隔离。
- `P/F` 放慢 TX、缩短 RX 的延迟生效，以及另两种立即生效组合。
- Demand 模式静默、查询/响应及退回 Asynchronous。
- `Detect Mult == 1` 与普通倍数的抖动区间和确定性抖动源。
- 首包四元组匹配和后续 Discriminator 分发。
