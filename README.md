# QUIC 丢包检测 / PTO / BBRv2（零外部依赖）

一个纯 Go（仅依赖标准库）实现的可导入 QUIC 传输控制包集合，按
[RFC 9000](https://www.rfc-editor.org/rfc/rfc9000) 与
[RFC 9002](https://www.rfc-editor.org/rfc/rfc9002) 实现三包号空间的丢包
检测与 PTO 定时器，并实现 BBRv2 拥塞控制状态机。所有时间推进都由调用方
注入的单调时钟驱动，因此整个协议栈可用于位级确定性的网络仿真。

## 包结构

| 包 | 职责 |
| --- | --- |
| `clock` | 显式单调时间源：`Time`/`Duration`（纳秒整数）、`Clock` 接口与 `ManualClock`。协议栈从不读取墙上时钟。 |
| `quic` | RFC 9002 丢包检测引擎：三包号空间、ACK 帧编解码、RTT 估计、丢包阈值、PTO 定时器、ECN 增量处理。 |
| `bbrv2` | BBRv2 状态机：Startup / Drain / ProbeBW(Cruise/Refill/Up/Down) / ProbeRTT，滑窗最大带宽、min_rtt 过滤器、`inflight_hi`/`inflight_lo` 边界。 |
| `netsim` | 离散事件、确定性网络仿真器（独立 goroutine-free 事件队列），用于端到端测试。 |
| `example` | 最小可运行示例（`go run ./example`）。 |

## RFC 9002 落点

- **三个包号空间**：`quic.SpaceInitial` / `SpaceHandshake` / `SpaceAppData`
  各自维护在途集合（按包号有序）、最大已确认包号与独立 PTO 计数
  （`quic/handler.go`、`quic/timer.go`）。
- **丢包判定（§6.1.1）**：
  - 包号阈值：某包小于 `largest_acked - (kPacketThreshold - 1)`（默认 3 包）；
  - 时间阈值：在途时间超过 `9/8 * max(smoothed_rtt, latest_rtt)`，整数运算。
- **ACK 帧（RFC 9000 §19.3）**：支持多段 ACK Range、ACK_ECN 变体的线格式
  编解码（变长整数），乱序/重复 ACK 按 `largest_acked` 幂等处理。
- **RTT 与 ack_delay（§5.3.1）**：握手确认前完全忽略 ack_delay（防止首包
  RTT 被异常放大）；确认后按 `max_ack_delay` 截断；确认时重置 min_rtt 过滤器。
- **PTO（§6.2）**：`smoothed_rtt + max(4*rttvar, 1ms) + max_ack_delay`，
  握手未确认时 Initial/Handshake 空间 PTO 翻倍，超时按 2 的指数退避；
  收到非空 ACK 后重置退避计数。单一定时器在 loss-time 与 PTO 之间取最早者。
- **空间丢弃（§6.4）**：丢弃空间时在途字节经 `OnDiscarded` 移出，**不计入
  丢包**，也不污染拥塞控制统计。
- **ECN（§7.2 / A.10）**：校验 ECN 计数单调，回退即协议错误；只把 CE
  **增量**连同本次 ACK 包数上报控制器，与包丢失是两条独立信号。

## BBRv2 落点（`bbrv2`）

- 四状态：`Startup`、`Drain`、`ProbeBW`（`Cruise`/`Refill`/`Up`/`Down`
  子相位）、`ProbeRTT`，以及对应 pacing gain（2/ln2、其倒数、1.25、0.75、1）。
- 模型变量：10 轮滑窗最大交付速率 `btlBw`、10 秒 min_rtt 过滤器、
  BDP、`inflight_hi`（高水位）/`inflight_lo`（下界）。
- 退出 Startup：连续 3 轮带宽增长低于 25%，或单轮丢包率 ≥ 2%，或
  ECN-CE 比例超过 alpha（默认 1/2）；退出时记录 `inflight_hi` 并进入 Drain。
- ProbeBW：Up 探测遇丢包/ECN 即收缩 `inflight_hi` 并回退 Cruise/Down；
  ECN 按标记包数下调高水位，不触碰 inflight 字节。
- ProbeRTT：min_rtt 过滤器过期（10s）后进入，cwnd 收缩到 4 个包并维持
  200ms，随后回到 ProbeBW。
- 硬性不变量：任何状态下 `cwnd >= 2 * MaxDatagramSize`；全部运算为整数，
  仿真可逐位复现。

## 快速上手

```go
clk := clock.NewManualClock()
cc := bbrv2.New(clk, bbrv2.Config{MaxDatagramSize: 1200})
h := quic.NewHandler(clk, cc, quic.Config{})
h.Config().OnRTTSample = cc.ObserveRTT // 自动喂 min_rtt 样本
h.HandshakeConfirmed()

h.Sent(quic.SpaceAppData, &quic.SentPacket{
    PacketNumber: 0, Size: 1200, SendTime: clk.Now(),
    AckEliciting: true, InFlight: true, IsRetransmittable: true,
})
// 推进注入时钟、收 ACK：
h.ReceiveAck(quic.SpaceAppData, &quic.AckFrame{
    LargestAcked: 0,
    Ranges:       []quic.AckRange{{Smallest: 0, Largest: 0}},
})
// 定时器驱动：
if h.AlarmDue() { h.OnTimeout() }
```

## 测试

```
go test -race ./...
```

覆盖：ACK 多段 range 编解码、ack_delay 截断、乱序 ACK、三包号空间隔离、
握手空间丢弃（非丢包）、PTO 指数退避与重置、ECN 增量与回退检测、
BBRv2 状态转换 / 最小窗口 / ProbeRTT、以及 `netsim` 下的带宽突变收敛与
确定性重放（同一脚本两次运行结果完全一致）。
