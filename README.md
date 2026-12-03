数据中心微秒级 RPC 传输层采用 Homa 接收端驱动拥塞调度协议：发送方先无需等待握手直接发出首个 RTT 容量内的 Unscheduled 分组（携带消息总长与未调度偏移声明），后续超出部分必须严格等待接收方下发的 `GRANT` 信用额度分组才能继续发射；接收方维护所有活跃入向 RPC 的剩余字节数，严格按最短剩余处理时间优先（SRPT）把有限的链路超额认购带宽额度分配给当前剩余字节最少的一批消息，并在某发送端停滞或丢包超时后及时回收被其占用的幽灵授权额度以免接收链路饥饿。请为高性能 RPC 运行时实现可导入的 Go Homa 接收端 Grant 调度与消息重装包（仅用标准库）。包需实现：带未调度上限与分段偏移乱序重组的双向消息状态机、基于剩余字节数的 SRPT 优先级排序及按优先级队列/超额因子 `overcommit` 动态分配多档优先级 `GRANT` 增量、`BusyTimeout` 沉默发送方挂起与额度动态抢占迁移、以及发送端严格遵循 `grantedOffset` 上限的增量分段吐包与重传调度。通过多大小消息混跑长尾流防饿死、发送方骤停额度秒级回收与乱序丢包重装测试验证低尾延迟与无死锁性。

## 实现

`package homa` 位于模块根目录，仅使用标准库，可直接导入：

```go
import homa "prescreen.local/ps-0b04fd8109"
```

核心数据结构：

- `Receiver` 按 `MessageID` 维护入向消息：总长、未调度偏移、已收区间（`spanSet`）、已授权区间、剩余字节、优先级、静默状态。
- `Sender` 维护出向消息：未调度游标、已调度游标、`grantedOffset`、授权区间、已发区间、重传区间。
- `Packet` 同时用于两个方向；数据包必带 `MessageLength` 和 `UnscheduledOffset`，接收方由此确定 Grant 起点，单包丢失也不会隐藏未调度前沿。

调度行为：

- 发送端先发 `min(UnscheduledLimit, MessageLength)` 字节，不等待握手；之后只发落在 Grant 区间内、且 `Offset+Length <= grantedOffset` 的分段。
- 接收方按 `MessageLength - ReceivedBytes` 做 SRPT 稳定排序，并映射到 `Priorities` 档网络优先级（0 最高）。
- 有效授权窗口为 `overcommit * WindowBytes`（`WindowBytes` 缺省由带宽 × RTT 推导）。每次调度在剩余窗口内按 SRPT 顺序发放增量 Grant；`MaxGrantPerMessage` 可限制单轮增量。
- 静默超过 `BusyTimeout` 的消息：回收其未完成授权额度、挂起、并向发送端下发 `KindRevoke` 把 `grantedOffset` 回退到 `max(SentThrough, UnscheduledOffset)`；释放出的窗口立即按 SRPT 分给其他消息。
- 挂起消息在 `ResumeAfter` 后获得一个不超过 `ProbeGrantBytes` 的探测 Grant，避免“回收—静默—再回收”造成死锁；任一数据包到达也会立即解除挂起。
- 超过 `ResendTimeout` 无新字节时，接收方对 `[0, horizon)` 内的空洞发 `KindResend`（`horizon = max(SentThrough, UnscheduledOffset, grantedOffset)`）；发送端把重传区间排到最高优先级，重传不受新 Grant 限制但不越过消息长度。

默认值：`SegmentSize=4KiB`、`UnscheduledLimit=16KiB`、`Priorities=8`、`BusyTimeout=2s`、`Overcommit=1`。`Receiver` 与 `Sender` 内部有互斥锁，可并发调用。

## 使用

```go
recv := homa.NewReceiver(homa.ReceiverOptions{
    SegmentSize: 4096,
    WindowBytes: 64 * 1024,
    Overcommit:  1.5,
    Priorities:  8,
    BusyTimeout: 2 * time.Second,
})
send := homa.NewSender(homa.SenderOptions{
    SegmentSize:      4096,
    UnscheduledLimit: 16 * 1024,
})

_ = send.AddMessage(1, payload)

// 数据路径：发送端产包 -> 接收端重装；回程 Grant/Resend/Revoke -> 发送端。
for _, p := range send.NextPackets(now, 64) {
    outcome, err := recv.HandlePacket(p, now)
    if err != nil { /* handle */ }
    if outcome.Completed != nil { /* message delivered */ }
    for _, q := range outcome.Outbound {
        _ = send.HandlePacket(q, now)
    }
}
for _, q := range recv.Poll(now) { // 超时、探测、Grant
    _ = send.HandlePacket(q, now)
}
```

`Receiver.Poll`/`Schedule` 负责超时维护与授权发放；若设置 `DisableAutoSchedule`，`HandlePacket` 不再自动调度，适合批量收包后统一调用 `Poll`。

## 验证

```sh
go test ./...
go test -race ./...
go vet ./...
```

测试覆盖：乱序重装与重复分段、SRPT/优先级档位、`overcommit` 窗口扩张、`BusyTimeout` 幽灵额度回收与迁移、未调度/已调度丢包重传、严格 `grantedOffset` 吐包与 Revoke 回退、停滞发送方恢复，以及 120+ 短消息与 3 条 2MiB 长流混跑的长尾/无死锁仿真。
