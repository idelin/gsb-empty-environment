# quic_rfc9002

零外部依赖、C++17、header-only 的 QUIC 丢包检测与 NewReno 拥塞控制实现，遵循
RFC 9002。库不负责收发报文，只维护恢复状态机：调用方报告发送、ACK、超时、握手
确认、抗放大限制与密钥丢弃事件，库返回待重传的丢失包和需要发送的 PTO 探测空间。

## 头文件

主入口：

```cpp
#include "quic/rfc9002/loss_detection.hpp"
// 或 "quic_rfc9002.hpp" / "rfc9002.hpp" / "quic/rfc9002.hpp"
```

所有符号位于 `quic::rfc9002`。时间使用 `std::chrono::steady_clock::time_point`，
便于调用方注入确定性时钟。

## 快速示例

```cpp
using namespace quic::rfc9002;

Rfc9002LossDetection recovery(
    EndpointRole::Client,       // 端点角色
    1200,                       // max_datagram_size
    Clock::now());

recovery.OnPacketSent(PacketNumberSpace::Initial, 0, sent_time,
                      1200, true, true);

std::optional<TimePoint> deadline = recovery.GetLossDetectionTimer();

AckFrame ack;
ack.largest_acked = 0;
ack.ranges.push_back(PacketNumberRange{0, 0});
ack.ack_delay = std::chrono::milliseconds(0);
AckResult acked = recovery.OnAckReceived(
    PacketNumberSpace::Initial, ack, now);

TimeoutResult fired = recovery.OnLossDetectionTimeout(now);
if (fired.type == TimeoutResult::Type::LossDetection) {
  // fired.lost_packets: 按包阈值或时间阈值判定的丢失包
} else if (fired.type == TimeoutResult::Type::Pto) {
  // fired.probe_space: 需要发送 ACK-eliciting 探测包的空间
}
```

`GetLossDetectionTimer()` 返回 `std::nullopt` 表示定时器未武装。收到丢失包结果后，
调用方负责执行重传；`LostPacket::bytes` 已从 `bytes_in_flight` 扣除。

## 已实现的 RFC 9002 规则

- 三个包号空间完全独立维护 `largest_acked_packet`、`loss_time`、
  `time_of_last_ack_eliciting_packet` 与在途包表；RTT 估计
  (`smoothed_rtt`、`rttvar`、`min_rtt`)、`pto_count` 和全局
  `loss_detection_timer` 由连接共享。
- 仅当 ACK 的新 `largest_acked` 被新确认，且该 ACK 至少确认了一个新的
  ACK-eliciting 包时才采样 RTT。乱序/历史 ACK、重复 ACK、只确认
  non-ACK-eliciting 包的 ACK 均不会更新 RTT。
- `Initial`/`Handshake` 永不扣减 ACK delay；`ApplicationData` 仅在
  `handshake_confirmed` 后扣减，且先受 `max_ack_delay` 限制，调整后的 RTT
  不低于 `min_rtt`。首个 RTT 样本不扣减 ACK delay。
- 包阈值丢包：`largest_acked - packet_number >= 3`。时间阈值丢包：
  `max(1.125 * max(latest_rtt, smoothed_rtt), 1ms)`。两种检测都只作用于
  位于被确认包之前且仍在途的包。
- NewReno 单次恢复期：同一恢复期内只减半一次；恢复期由 `recovery_start_time`
  界定。初始窗口按
  `min(10*MDS, max(2*MDS, 14720))`，最小窗口为 `2*MDS`。
- 全局定时器优先选择最早的 `loss_time`；否则选择各空间中最早的 PTO。
  只有握手确认后的 `ApplicationData` 才在 PTO 中加入 `max_ack_delay`。
  `pto_count` 指数退避，任何新确认的 ACK-eliciting 包都会将其清零。
- 服务端处于 anti-amplification limit 时不武装 PTO；已存在的丢包定时器仍优先。
  客户端尚未确认握手时，即使没有在途 ACK-eliciting 包，也会从当前时刻武装
  `Initial` PTO，避免握手死锁。
- `OnPacketNumberSpaceDiscarded(space)` 清空该空间在途包、回收
  `bytes_in_flight`、重置该空间状态并重算全局定时器。
- 持久化拥塞要求有 RTT 样本、连续区间没有 ACK 或仍在途 ACK-eliciting 包，
  且最早与最晚丢失包的发送时间跨度大于 `3 * PTO`；触发后 `cwnd` 与
  `ssthresh` 重置为 `2 * max_datagram_size`。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

测试目标以 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译，覆盖三空间联合
PTO、抗放大暂停、密钥丢弃回收、RTT 采样限制、双阈值丢包、单恢复期减半与持久化
拥塞。
