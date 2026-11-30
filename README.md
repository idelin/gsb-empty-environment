QUIC 协议（`RFC 9000`/`RFC 9002`）将包序号拆分为 `Initial`、`Handshake` 与 `ApplicationData` 三个独立编号空间，并把 ACK 延迟、探针超时（PTO）、持续拥塞（Persistent Congestion）与 ECN 路径验证耦合在一起；若在丢弃旧空间、抗放大限制（anti-amplification）或 ECN 计数器回退检测上处理失当，会造成连接假死或误降窗。为 QUIC 传输引擎交付零外部依赖 Go 可导入包。要求：1）维护三个编号空间的在途包表（区分 `ack_eliciting` 与 `in_flight` 标志）、`largest_acked`、`time_of_last_ack_eliciting_packet` 及按 RFC 9002 §5.3 实现 `smoothed_rtt`/`rttvar`/`min_rtt`/`latest_rtt` 更新（仅当最新确认的 `largest_acked` 为新确认且至少包含一个 `ack_eliciting` 包时采样 RTT，且仅在 `ApplicationData` 空间按 `max_ack_delay` 限幅扣减 `ack_delay`）；2）实现混合丢包检测：同时按包阈值（`kPacketThreshold = 3`）与时间阈值（`max(kTimeThreshold * max(latest_rtt, smoothed_rtt), kGranularity)`）判定丢包，未达时间阈值的疑似丢包须精确计算下一次 `loss_time` 定时器；3）实现 RFC 9002 §6.2 丢包/PTO 定时器调度与指数退避（`pto_count`），包含客户端未验证地址前服务端受 3 倍抗放大限制不设 PTO 的规则，以及 `Handshake` 未确认前 `ApplicationData` 不触发 PTO、丢弃空间时释放对应 `bytes_in_flight` 并重算定时器；4）实现持续拥塞检测（连续丢包时间跨度超过 `3 * (smoothed_rtt + max(4*rttvar, kGranularity) + max_ack_delay)` 且跨度内不含已确认包）及 RFC 9000 §13.4.2.1 ECN 验证状态机（检测 `ECT(0)`/`ECT(1)`/`ECN-CE` 三计数器总增量小于新确认包数、任意计数回退或非 ECN 包被计入时立即降级关闭 ECN，仅在合法新增 `ECN-CE` 时上报拥塞事件）。单元测试须覆盖三空间独立丢包、抗放大阻塞 PTO、持续拥塞窗口重置与四类 ECN 伪造/异常降级场景。

## 实现概览

包名 `quic`，模块路径 `prescreen.local/ps-4e8f68e751`，仅使用 Go 标准库。包不执行 I/O，也不自行创建定时器：所有状态迁移都接受显式时间戳，调用方通过 `NextTimer` 取得唯一应布防的定时器（loss 定时器优先于 PTO），到期后调用 `OnLossDetectionTimeout`。

| 文件 | 职责 |
| --- | --- |
| `constants.go` | `kGranularity`、`kPacketThreshold`、`kTimeThreshold`、`kPersistentCongestionThreshold`、空间与错误定义 |
| `space.go` | 三个独立编号空间的在途包表，`ack_eliciting` 与 `in_flight` 独立记账 |
| `rtt.go` | RFC 9002 §5.3 RTT 估计器 |
| `recovery.go` | ACK 处理、混合丢包检测、loss/PTO 调度、退避、抗放大、空间丢弃、持续拥塞 |
| `congestion.go` | `CongestionController` 接口与 RFC 9002 §7 的 `NewReno` 实现 |
| `ecn.go` | RFC 9000 §13.4.2.1 ECN 验证状态机与四个降级原因 |
| `ack.go` | ACK 帧模型、区间排序合并与最大确认号计算 |

## 使用方式

```go
import (
	"time"

	quic "prescreen.local/ps-4e8f68e751"
)

r, err := quic.New(quic.Config{
	MaxDatagramSize: 1200,
	MaxAckDelay:     25 * time.Millisecond,
	InitialRTT:      333 * time.Millisecond,
	IsServer:        true,
	ECNEnabled:      true,
})

// 发送路径：记录每个已发包（ACK-only 包 AckEliciting=false、InFlight=false）。
err = r.OnPacketSent(now, quic.SentPacket{
	Space:        quic.SpaceInitial,
	PacketNumber: pn,
	Size:         len(pkt),
	AckEliciting: true,
	ECN:          quic.ECT0,
})

// 接收路径：服务端先登记收到的字节数，用于 3 倍抗放大预算。
r.OnBytesReceived(len(datagram))
out, err := r.OnAckReceived(now, quic.SpaceInitial, quic.AckFrame{
	Ranges:   []quic.PacketNumberRange{{Smallest: 3, Largest: 5}},
	AckDelay: peerAckDelay,
	ECN:      &quic.ECNCounts{ECT0: 3},
})
for _, p := range out.Lost { /* 拥塞记账 + 通知上层重传 */ }
if out.ECNFailed { /* 停止发送 ECN 标记 */ }

// 定时器：每次状态变化后重新取一次。
if timer, ok := r.NextTimer(); ok {
	armTimer(timer.Deadline.Sub(now))
}
// 定时器到期：
timeout, err := r.OnLossDetectionTimeout(now)
// timeout.Kind == quic.TimeoutPTO 时按 timeout.Space 发送 timeout.ProbePackets 个探针。
```

## 关键语义

- **RTT 采样**：仅当 ACK 帧的最大确认号首次被确认且新确认集合中含至少一个 ack-eliciting 包时采样；`ack_delay` 只在 `ApplicationData` 空间按 `min(ack_delay, max_ack_delay)` 扣减，且要求扣减后不低于 `min_rtt`。
- **混合丢包**：包阈值 `pn + 3 <= largest_acked` 或时间阈值 `time_sent <= now - loss_delay`；未达时间阈值的包记录精确的 `loss_time = time_sent + loss_delay`。
- **PTO**：`(smoothed_rtt + max(4*rttvar, kGranularity)) * 2^pto_count`，`ApplicationData` 仅在握手确认后参与调度并额外加一次 `max_ack_delay`；服务端地址未验证且 3 倍预算耗尽时不布防 PTO，但 loss 定时器不受影响。
- **丢弃空间**：释放该空间全部 `bytes_in_flight`，清除其 `loss_time` 与 ack-eliciting 时间戳，下一次 `NextTimer` 自动基于剩余空间重算。
- **持续拥塞**：以所有空间中最早/最晚 ack-eliciting 丢包发送时间为跨度，严格超过 `3 * (smoothed_rtt + max(4*rttvar, kGranularity) + max_ack_delay)` 且跨度内无任何已确认包时，将拥塞窗口重置为 `2 * max_datagram_size` 并清零 `pto_count`；无 RTT 采样时不判定。
- **ECN 降级**：任一计数器回退、三计数器总增量小于/大于可标记的新确认包数（含非 ECN 包被计入）、或 ECN-CE 增量超过可标记包数时，立即进入 `ECNStateFailed` 并停止 ECN；只有校验通过且 ECN-CE 增量大于零才上报一次拥塞事件。

## 测试

```sh
go test ./...
go test -race ./...
```

测试覆盖：三个编号空间独立丢包、包阈值与时间阈值丢包、`loss_time` 精确定时、PTO 指数退避与 ACK 复位、握手确认前的 `ApplicationData` PTO 抑制、服务端抗放大阻塞/解除、空间丢弃后的字节与定时器重算、持续拥塞窗口重置与“跨度内含已确认包”反例，以及 ECN 的计数回退、总增量不足、非 ECN 包被计入、伪造 ECN-CE 四类降级场景和合法 CE 拥塞事件。

## 非目标

本包只负责恢复状态机：不实现握手、密钥更新、包构造/解析、pacing、多路径或 spurious loss 回滚；拥塞控制提供可替换接口，默认 `NewReno` 仅实现 RFC 9002 的窗口增长与 0.5 降窗。
