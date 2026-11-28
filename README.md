# Zero-dependency deterministic Raft

一个零外部依赖、纯内存、确定性的 Go Raft 状态机包。它不绑定真实套接字、不启动
goroutine：调用方用 `Step(msg)` 注入消息，用 `Ready()` 取出待发送消息、待持久化
日志、待应用条目和已确认的 `ReadState`，再用 `Advance()` 确认。

模块根包和 `prescreen.local/ps-7abef39662/raft` 子包均可导入。

## 驱动循环

```go
n := raft.NewNode(raft.Config{
    ID:            1,
    Peers:         []raft.NodeID{1, 2, 3},
    ElectionTick:  10,
    HeartbeatTick: 1,
    PreVote:       true,
    CheckQuorum:   true,
})

for {
    rd := n.Ready()
    for _, m := range rd.Messages {
        transport.Send(m) // 由调用方决定路由/丢弃
    }
    for _, e := range rd.CommittedEntries {
        stateMachine.Apply(e)
    }
    if rd.Snapshot != nil {
        stateMachine.Restore(rd.Snapshot)
    }
    for _, r := range rd.ReadStates {
        releaseLinearizableRead(r.RequestCtx, r.Index)
    }
    n.Advance(rd)
}
```

`Tick()` 推进逻辑时钟；`Step(Message{Type: MsgHup})` 可立即触发一次选举。

## 主要 API

- `NewNode(Config) *Node` / `NewRaft` / `New`
- `(*Node).Tick()`、`Step(Message) error`、`Ready() Ready`、`Advance(...Ready)`
- `(*Node).Propose(data []byte) (uint64, error)`
- `(*Node).ProposeConfChange(ConfChange) (uint64, error)`
- `(*Node).ReadIndex(ctx []byte) error`
- `(*Node).CreateSnapshot(index uint64, data []byte) error`
- `(*Node).Configuration()`：日志末尾最新配置；`CommittedConfiguration()`：已提交配置
- `Configuration.Quorum` / `QuorumIndex`：联合配置双多数派判定

## 安全规则

- Leader 只通过提交本任期 `NoOp`（或本任期其它条目）间接提交旧任期条目；
  `maybeCommit` 不会仅凭旧任期条目的多数派推进 `commitIndex`。
- `PreVote` 使用 `campaignTerm = term+1` 发送探测，但不修改本地 `term`；心跳
  租约未过期、已知 Leader 仍存活时拒绝探测。`CheckQuorum` 用当前生效配置
  （联合配置需双多数派）检查活跃节点，失去多数派立即退位。
- 配置以日志中最新配置条目为准，未提交的 `C_old,new` 也立即生效。因此日志截断
  掉未提交的 `C_old,new` 后，`effectiveConfig` 自动回退到 `C_old`。
- `C_old,new` 提交前，`ProposeConfChange` 返回 `ErrConfigChangeInProgress`；
  `C_old,new` 提交后 Leader 自动追加 `C_new`，`C_new` 提交后才允许下一次变更。
- 若 Leader 不在 `C_new` 中，提交 `C_new` 时先在退位前广播最终 `commitIndex`，
  然后立即转为 Follower。
- `ReadIndex` 在新 Leader 提交本任期 `NoOp` 前只排队、不确认；确认阶段按当前
  生效配置发心跳（联合配置需双方多数派），且只有 `appliedIndex >= readIndex`
  才通过 `Ready.ReadStates` 释放。
- Learner 参与复制但不投票、不计入多数派；`InstallSnapshot` 的
  `Snapshot.Conf` 保存快照点生效的配置，联合配置不会被快照安装“抹平”。

## 测试

```bash
go test ./...
```

`raft_test.go` 内含确定性进程内集群驱动器，覆盖：联合共识单边多数派无法提交、
未提交 `C_old,new` 被新 Leader 截断回退、`PreVote` 隔离节点重连不扰动任期、
新 Leader `NoOp` 前的 `ReadIndex` 阻塞、联合配置 `ReadIndex` 双多数派确认、
旧 Leader 自移除退位、Learner 晋升，以及快照安装保持联合配置。
