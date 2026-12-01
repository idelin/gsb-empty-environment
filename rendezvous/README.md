# rendezvous

零外部依赖（仅 Go 标准库）的弹性 Rendezvous 与分片检查点恢复协调包，面向大规模分布式训练编排面。

导入路径：`prescreen.local/ps-61053c8ea1/rendezvous`

## 能力

- **弹性轮次共识**：`MinNodes <= N <= MaxNodes`；每轮收集 `Join`，在达到 `MaxNodes` 时立即原子闭合，或在首次达到 `MinNodes` 后满足 `JoinTimeout` 窗口时闭合。
- **单调世代与连续 Rank**：每次成员集合变更（初始加入、新节点加入、优雅离开、驱逐、心跳超时故障）都产生单调递增的 `rendezvousRound`，闭合时按确定性策略（默认 NodeID 字典序）重排为连续 `[0..N-1]`。
- **代际围栏**：过期轮次的迟到心跳与梯度提交返回 `ErrStaleRound`；Rank 越界或 Rank/Node 不匹配分别返回 `ErrInvalidRank` / `ErrRankMismatch`。
- **故障检测与重启共识**：后台扫描器按 `HeartbeatTimeout` 判定活跃视图成员失活，自动开启故障轮次；同 ID 重启节点与存活者重新 `Join` 后收敛到新视图。
- **分片检查点**：`CheckpointManager` 按 `globalStep` 收集每个 Rank 的分片确认（SHA-256），支持内存与原子落盘 `ShardStore`；全部必需分片持久化且校验通过后，才在同一临界区原子推进 `latestValidCheckpointStep`。部分落盘/校验失败的步骤永远不会成为最新有效检查点。
- **确定性 Resharding Plan**：`BuildReshardPlan` 依据最新有效检查点的 `OldWorldSize` 与重启视图 `NewWorldSize`，对逻辑参数字节流做均衡连续分区，生成每个新 Rank 的 `SourceSlice` 重映射表与稳定 `PlanID`；`ExecuteReshard` 先逐一校验旧分片校验和再切片拼接，脏/损坏检查点整体拒绝加载。
- **可观测**：`Config.EventHandler` 接收 `round_opened` / `round_closed` / `view_fenced` / `node_failed` / `heartbeat_rejected` / `commit_rejected` / `checkpoint_step_valid` 等事件，`Coordinator.EventLog()` 可查询历史。

## 快速使用

```go
coord, _ := rendezvous.NewCoordinator(rendezvous.Config{
    MinNodes: 3, MaxNodes: 8,
    JoinTimeout: 100 * time.Millisecond,
    HeartbeatTimeout: 300 * time.Millisecond,
    SweepInterval: 5 * time.Millisecond,
})
defer coord.Close()

handle, _ := coord.Join(ctx, rendezvous.JoinRequest{NodeID: "worker-0", SessionID: "s1"})
view, _ := handle.Wait(ctx) // 本轮闭合后返回含连续 Rank 的 View

_ = coord.Heartbeat(rendezvous.HeartbeatRequest{NodeID: "worker-0", RoundID: view.RoundID})
_, _ = coord.CommitGradients(rendezvous.GradientCommit{
    RoundID: view.RoundID, NodeID: "worker-0", Rank: view.Nodes[0].Rank, Step: 1,
})

cm := coord.Checkpoints()
_ = cm.BeginStep(1, view.WorldSize, 4096)
_ = cm.PersistShard(ctx, 1, rank, shardBytes, "worker-0") // 各 Rank 并发调用

plan, shards, err := cm.LoadLatestResharded(ctx, newView.WorldSize) // 弹性重启后重映射
```

完整可运行示例见 `../examples/usage/main.go`。

## 测试

```bash
go test ./rendezvous/          # 确定性单测 + 9s 混沌故障注入 + 高并发围栏 churn
go test -race ./...            # 竞态检测
go run ./examples/usage        # 4->3 弹性缩容 + 检查点重映射端到端演示
```

混沌测试 `TestChaosFaultInjectionElasticRendezvousAndCheckpoint` 以 6 节点为基线，在约 9 秒内高频 kill/重启随机节点，驱动事件化分片检查点（每三个周期故意缺一个分片），并断言：

- 所有闭合视图的 RoundID 严格递增、Rank 恰好为 `[0..N-1]`、WorldSize 始终在 bounds 内；
- 混沌期间确实发生旧轮次心跳/提交围栏拒绝；
- 部分落盘步骤从未完成、无法生成 Reshard Plan；
- 最新有效检查点按最终视图 WorldSize 重映射后，重组字节与确定性原始字节流完全一致。

`TestGenerationFencingConcurrentChurn` 以 20 个世代、每世代 16 个 goroutine × 25 次旧轮次心跳/提交洪流，断言所有陈旧调用均被围栏拒绝、新世代流量正常。
