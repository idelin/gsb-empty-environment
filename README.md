为多地域分布式事务存储实现可导入的 Go 混合逻辑时钟（HLC）与不确定性读重启引擎包（零外部依赖）。每个节点维护受最大时钟偏斜 maxOffset 约束的 HLC（physical, logical），实现本地推进、收到远端时间戳合并（超过 physical + maxOffset 时立即返回时钟偏斜超限错误）以及全局严格全序比较。在多版本键值分片上实现事务读不确定性窗口处理：当读事务以 readTS 读取某键时，若发现存在版本时间戳落在 (readTS, maxTS]（其中 maxTS = readTS + maxOffset，且排除已在 ObservedTimestamps 确认因果晚于本事务的节点）内，必须抛出 ReadWithinUncertaintyIntervalError 并携带冲突时间戳以触发事务将 readTS 推进至冲突时间重试，同时结合事务写意图（Write Intent）推送（PushTxn）与时间戳缓存（Timestamp Cache，记录已读键最高读时间戳，阻止后续写事务在低于该读时间戳处提交以防止破坏已读快照）。通过多节点注入时钟偏斜与乱序并发读写测试验证外部一致性（Strict Serializability）与零陈旧读。

## 包结构

仅依赖 Go 标准库（零外部依赖），module path 为 `prescreen.local/ps-76a561d8b7`。

- `hlc` — 混合逻辑时钟
  - `Timestamp{WallTime, Logical}`：严格全序，先比物理分量、再比逻辑分量；提供 `Compare/Before/After/Next/Add`。
  - `Clock`：`Now()` 本地推进（物理不动则逻辑自增，物理前进则逻辑归零）；`Update(remote)` 合并远端时间戳，当 `remote.WallTime > localPhysical + maxOffset` 时立即返回 `ErrMaxOffsetExceeded` 且不改变时钟状态。
  - `Manual`：可注入/推进的物理时钟，供确定性测试制造时钟偏斜。
- `mvcc` — 分片多版本事务引擎
  - 不确定性读：`Shard.Get` 扫描落在半开区间 `(readTS, readTS+maxOffset]` 的版本，命中即返回携带 `ConflictTS` 的 `ReadWithinUncertaintyIntervalError`；`ObservedTimestamps` 排除已确认因果早于本事务的节点。
  - 写意图与 `PushTxn`：未提交值以 intent 存放；读遇 intent 推送持有者读时间戳，写遇 intent 按优先级中止（abort）或返回可重试冲突。
  - 时间戳缓存：记录每键最高读时间戳，提交时间 `<=` 该值的外事务写入返回 `WriteTooOldError`，防止破坏已服务快照。
  - 写-写冲突：提交时检测读快照之后出现的新版本，返回 `WriteConflictError` 以防读-改-写丢失更新。
  - `Runner.RunInTxn`：对上述所有可重试错误透明重启，单调推进读时间戳下界，直到提交或达到 `MaxRestarts`。

## 快速使用

```go
maxOffset := 250 * time.Millisecond
clockA := hlc.NewClock(nil, maxOffset) // nil 表示使用真实墙钟
clockB := hlc.NewClock(nil, maxOffset)

shardA := mvcc.NewShard("node-a", clockA, maxOffset)
shardB := mvcc.NewShard("node-b", clockB, maxOffset)
cluster := mvcc.NewCluster([]*mvcc.Shard{shardA, shardB})

runner := mvcc.NewRunner(cluster, clockA, 1)
err := runner.RunInTxn(func(txn *mvcc.Txn) error {
    v, err := txn.Get("order/1") // 命中不确定性窗口会自动重启
    if err != nil {
        return err
    }
    return txn.Put("order/1", append(v, []byte("-x")...))
})
```

## 测试

- `go test ./...`：确定性单测（HLC 合并/偏斜、不确定性窗口、观察时间戳排除、时间戳缓存、意图推送/中止、回滚）。
- `go test ./... -race`：多节点注入时钟偏斜下的并发增量（无丢失更新）、严格可串行化栅栏读（无回退/陈旧读）、跨分片原子写（无撕裂读）。
