# broker

零外部依赖的 Go 分区存储与事务协调包，覆盖幂等生产、31 位序列号回绕、
两阶段事务、`LastStableOffset`（LSO）以及 `read_committed` /
`read_uncommitted` 双模式读取。

```go
import broker "prescreen.local/ps-13303975a4"
```

## 分层 API

| 类型 | 职责 |
| --- | --- |
| `ProducerStateManager` | 按 `ProducerID` 维护 Epoch、期望序列号和 5 条批次环形窗口 |
| `TransactionCoordinator` | `Empty -> Ongoing -> PrepareCommit/PrepareAbort -> CompleteCommit/CompleteAbort` 状态机 |
| `Partition` | 分配 offset、未决事务表、LSO、`AbortedTransactions` 索引、读取隔离 |
| `Broker` | 将生产、协调器和多分区控制标记连接为端到端流程 |

所有状态对象均可并发使用。事务操作在 `Broker` 层串行化，防止 prepare 与追加
交错；分区和生产者的内部状态分别由独立锁保护。

## 序列号语义

- 序列号只使用 `0..INT32_MAX`，`NextSequence(INT32_MAX) == 0`。
- 每个分区独立维护生产者的期望序列号。
- 精确命中最近 5 条批次的 `[baseSeq,lastSeq]` 时返回原 `firstOffset`，且不消耗新 offset。
- 低于当前 Epoch 返回 `PRODUCER_FENCED`；更高 Epoch 会重置期望序列号为 0。
- 跳过期望序列号返回 `OUT_OF_ORDER_SEQUENCE_NUMBER`；低于期望窗口且未命中返回
  `DUPLICATE_SEQUENCE_NUMBER`。

错误均为可比较的哨兵值，可直接使用 `errors.Is`。

## 事务与 LSO

- 同一 `TransactionalID` 再次调用 `InitProducerID` 会递增 Epoch；未完成的旧事务通过
  `InitProducerIDResult.Previous` 返回，并由 `Broker` 在参与分区写入 ABORT 标记。
- COMMIT/ABORT 完成标记支持幂等重放，不会重复追加控制批次。
- 分区 LSO 始终为：

  ```text
  min(所有未决事务的最小 firstOffset, HighWatermark)
  ```

- 写入 ABORT 控制标记时，事务从活跃表移除，并以数据 offset 范围和 ABORT 标记
  offset 登记到 `AbortedTransactions` 索引。
- `read_committed` 只返回 `offset < LSO` 的数据，并通过“事务身份 + offset 区间”
  过滤已中止批次；控制批次永远不会返回给消费者。
- `read_uncommitted` 可读取到 `HighWatermark`，包括未决或最终中止事务的数据，但
  同样不返回控制批次。

## 示例

```go
b := broker.NewBroker()
p0, _ := b.CreatePartition("orders", 0)
_, _ = b.CreatePartition("orders", 1)

init, _ := b.InitProducerID("checkout-42")
request := broker.AppendBatchRequest{
    ProducerID:      init.ProducerID,
    ProducerEpoch:   init.ProducerEpoch,
    BaseSequence:    0,
    LastSequence:    0,
    TransactionalID: "checkout-42",
    Records:         []broker.RecordInput{{Value: []byte("paid")}},
}
_, _ = b.Append(broker.TopicPartition{Topic: "orders", Partition: 0}, request)
_, _ = b.Append(broker.TopicPartition{Topic: "orders", Partition: 1}, request)

// 两个分区都写入 COMMIT 控制标记后才完成协调器状态。
_ = b.CommitTransaction("checkout-42")

result, _ := p0.ReadCommitted(0, 100)
for _, record := range result.Records {
    // result.LastStableOffset 保证所有 record.Offset 均小于 LSO。
    _ = record
}
```

注意：生产者序列号按分区独立。上例对两个分区都从序列 0 开始是正确用法。

## 验证

```bash
go test ./...
go test -race ./...
go vet ./...
```

测试覆盖 5 批窗口乱序与重传、跨 `INT32_MAX` 回绕、旧 Epoch 隔离、多事务并发
交错提交/中止、LSO 跃迁、分页读取，以及 `read_committed` 对 ABORT 数据批次的
精确过滤。
