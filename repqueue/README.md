# repqueue — 复制队列状态机与 SAC 调度包

基于 Go 标准库实现、可嵌入消息代理内核的复制队列（RabbitMQ Quorum Queue 风格）状态机。

## 设计要点

- **确定性复制状态机**：`Enqueue` / `Checkout`（派发）/ `Ack`（`Settle` 别名）/
  `Return`（`Nack`）/ `ConsumerUp` / `ConsumerDown` 全部建模为带单调 `LogIndex`
  （从 1 开始，压缩后不复用）的 `Command`，经 `Log.Append` 入日志后由
  `State.Apply` 按序应用。主从副本应用相同日志前缀后，队列顺序、在途投递表、
  消费者表与 `DeliveryCount` 完全一致；快照编码为规范化二进制（切片保序、map 按键排序），
  等价状态产生**比特相同**的快照字节。
- **双调度模式**（`Config.Mode`）：
  - `SAC`：只向注册序号最小的在线消费者派发；其余为热备。热备在活跃消费者注销前
    调用 `Checkout`/`Dispatch` 只会得到空批次。
  - `RoundRobin`：`Kernel.Dispatch` 按注册顺序在在线消费者间公平轮询（游标
    `rrCursorSeq` 进入快照）；显式 `Checkout(id, max)` 允许任意在线消费者拉取。
- **SAC 故障转移**：`ConsumerDown` 是一条原子命令，先从消费者表删除旧消费者，再按
  该消费者 `byConsumer` 记录的**原始派发相对顺序**把全部未确认消息作为一个批次前插
  队头；随后 `Failover(active, max)` 会紧接着向新的最早注册热备追加一条 `Checkout`，
  实现无缝切换。日志顺序 + 单命令原子性保证旧消费者未注销前不可能向新消费者提前派发。
  断开（直接 `ConsumerDown`）与超时（`HeartbeatMonitor.Expire` + 可注入时钟）走同一路径。
- **DeliveryLimit 精确死信**：`Checkout` 派发时 `Message.DeliveryCount` 递增（第 N 次
  投递尝试）。退回/故障转移按严格规则 `DeliveryCount > DeliveryLimit` 判定：
  等于上限的第 `Limit` 次失败仍重入队头，第 `Limit+1` 次失败转入确定性 DLQ 列表
  （保留消息记录、`MovedIndex`、原因与计数）。`DeliveryLimit <= 0` 表示无限重试。
- **安全截断水位**：`LowestUnackedIndex()` 实时取所有在途未确认消息与 DLQ 待发消息的
  最小 `EnqueueIndex`（乱序 Ack 会让水位随最老未决消息结算而前移；无未决工作时返回
  `AppliedIndex`）。`TruncateToWatermark()` 仅删除 `Index < W` 的已结算前缀，保留最低
  未决偏移及其后全部命令。
- **快照 + 增量尾部恢复**：`SnapshotBytes`/`Compact` 生成包含残余队列、消息体与
  Headers、在途映射（含每消费者派发顺序）、消费者表、RR 游标、DLQ 列表与原因计数的
  紧凑确定性快照；`RestoreKernel(cfg, snapshot, tail)` 解码快照并按序重放
  `Index > LastIndex` 的增量尾部日志，保证不丢任何未确认/死信消息。

## 快速使用

```go
k := repqueue.NewKernel(repqueue.Config{Mode: repqueue.SAC, DeliveryLimit: 3})
_ = k.ConsumerUp("c1")
_ = k.ConsumerUp("c2")
_, _ = k.Enqueue("m1", []byte("hello"), nil)

res, _ := k.Checkout("c1", 10)       // c1 得到 m1，DeliveryCount=1
fo, co, _ := k.Failover("c1", 10)   // c1 下线：m1 按原顺序回队头，c2 立即重投，Count=2
_ = fo; _ = co
_ = k.Ack("c2", "m1")

snap, _ := k.SnapshotBytes()         // 或 k.Compact() 同时截断日志
restored, _ := repqueue.RestoreKernel(repqueue.Config{Mode: repqueue.SAC}, snap, k.Commands())
_ = restored
```

副本复制：Leader 侧 `k.Commands()` 取出带索引命令，Follower 侧逐条
`follower.ApplyRemote(cmd)`；相同前缀下 `SnapshotBytes()` 相等。

## 测试

```sh
go test ./repqueue/ -v
go test -race ./...
```

覆盖：SAC 四轮连续故障转移保序与投递次数、热备禁止提前派发、`DeliveryLimit`
边界精确死信（故障转移 + 显式 Return/Nack）、乱序 Ack 下水位推进与水位截断锚点、
快照 + 增量尾部恢复比特等价、压缩后恢复、主从同前缀比特等价、RR 公平轮询与游标持久化、
假时钟超时故障转移、快照编解码规范化/损坏检测、参数校验与并发竞态。
