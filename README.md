# mirror

`mirror` 是一个仅使用 Go 标准库的异地容灾块存储镜像日志与脑裂仲裁包。它模拟
RBD Mirroring 风格的有序 Tag、分片 Journal、客户端提交位置和多对象条带写入，
用于验证计划内主备切换、强制提升后的 Split-Brain 检出，以及人工选定胜出站点后的
精确回滚与差异块重同步。

包位于模块根目录，可这样导入：

```go
import mirror "prescreen.local/ps-ec3aed2384"
```

## 核心保证

- **先判谱系，后放数据**：备端先比较标签祖先链、关闭边界和已共享条目的内容；
  分叉时不会写入任何标签、日志条目、提交游标或块数据。
- **阻断态**：分叉后副本立即进入 `mirror.StateSplitBrain`（字符串
  `"SPLIT_BRAIN"`），`Append`、`Commit`、`ReplicateFrom` 等操作都被拒绝。
- **计划切换有边界检查**：主端关闭 Tag 并记录 `EndEntryTID`；备端必须已经持有
  `predecessor_entry_tid` 指向的那条条目，`Promote` 才会创建新 Tag 并开放写。
- **Tag 身份防碰撞**：Tag 身份同时包含 `OriginSite` 与递增 `TID`；即使断网期间两边
  独立分配了相同数字 TID，也不会把两个分支误认为同一分支。
- **增量恢复**：仲裁先回滚败方到共同分叉边界，再只复制与胜方不同的块区间。

## 数据模型

- `Tag`：`tag_tid`、`predecessor_tag_tid`、`predecessor_entry_tid`，以及用于跨站
  精确解析的数字引用站点字段。每个子 Tag 的 TID 严格大于父 Tag。
- `JournalEntry`：全局有序 TID，带 `Shard` 和一组 `Writes`；一条事件可原子地写
  多个对象。
- `CommitPosition`：按客户端维护的单调 Journal 游标。
- `Replica`：同时保存角色、状态、Tag 链、Journal、块区段和提交游标。

两个新副本都从共享的 genesis Tag 开始，因此第一次复制前就存在明确的共同祖先。

## 计划内切换

```go
primary := mirror.MustNewReplica("site-a", mirror.RolePrimary)
backup := mirror.MustNewReplica("site-b", mirror.RoleSecondary)

entry, err := primary.AppendStriped("client-1", 0,
    mirror.BlockWrite{ObjectID: "obj-a", Offset: 0, Data: []byte("payload")},
    mirror.BlockWrite{ObjectID: "obj-b", Offset: 0, Data: []byte("stripe")},
)
if err != nil { /* ... */ }
if err := primary.Commit("client-1", entry.TID); err != nil { /* ... */ }

report, err := mirror.PlannedSwitchover(primary, backup)
// report.ClosedTag 是主端关闭的旧 Tag。
// report.NewTag.PredecessorTagTID / PredecessorEntryTID 指向切换边界。
```

`PlannedSwitchover` 内部顺序是：

1. `primary.Demote()`，关闭写 Tag；
2. `backup.ReplicateFrom(primary)`，追平到关闭边界；
3. `backup.Promote()`，校验边界条目存在后创建新 Tag；
4. 把新 Tag 传播回旧主端，供后续增量复制。

如果备端尚未追平，`Promote` 返回 `mirror.ErrNotCaughtUp`。

## 强制提升与脑裂

```go
// 断网期间旧主端继续写；备端在本地已回放边界强制提升并写自己的分支。
_, _ = backup.ForcePromote()

// 重连后先从旧主端拉取。谱系比较在任何写入前发现分叉。
_, err := backup.ReplicateFrom(primary)
if errors.Is(err, mirror.ErrSplitBrain) {
    fork := backup.SplitBrain()
    // fork.CommonTagKey / ForkEntryTID 是精确的共同祖先与分叉条目边界。
}
```

`Fork` 同时记录：

- `CommonTag` / `CommonTagKey`
- `LocalTip` / `RemoteTip`
- `LocalBranchTag` / `RemoteBranchTag`
- `ForkEntryTID` / `ForkEntrySiteID`
- `LocalForkEntryTID` / `RemoteForkEntryTID`
- 人类可读的 `Reason`

### 人工仲裁

```go
result, err := mirror.ResolveSplitBrain("site-a", primary, backup)
// 或 mirror.Arbitrate(winner, loser)
```

仲裁会：

1. 回滚败方 Tag 和 Journal 到 `ForkEntryTID`；
2. 按保留的日志前缀重建块状态；
3. 回退指向被回滚条目的客户端游标；
4. 只把胜方存在差异的块区段复制到败方；
5. 采用胜方完整 Tag 链与日志后缀；
6. 胜方恢复 `PRIMARY/ACTIVE`，败方恢复 `SECONDARY/ACTIVE`。

`ResolutionResult.Deltas` 给出实际重同步的块区间，
`ResyncedBlocks` 给出区间数量。

## 中断续传

`ReplicateN(source, n)` / `ReplicateFromLimit(source, n)` 对每次新应用的条目数限流。
重复调用会按条目身份跳过已应用部分，因此可直接模拟断线重连：

```go
for _, n := range []int{2, 3, 1, 2} {
    _, _ = backup.ReplicateN(primary, n)
}
_, _ = backup.ReplicateFrom(primary) // 最终追平，不重复应用
```

## 主要 API

- 构造：`NewReplica`、`New`、`MustNewReplica`
- 写入与提交：`Append`、`AppendWrites`、`AppendStriped`、`AppendToShard`、
  `Commit`、`CommitEntry`
- 角色切换：`CloseTag`、`Demote`、`Promote`、`ForcePromote`、
  `PlannedSwitchover`
- 复制：`ReplicateFrom`、`ReplicateN`、`SyncFrom`、`ApplySnapshot`、
  `ResyncBlocks`
- 脑裂：`DetectFork`、`DetectSplitBrain`、`DetectForkAt`、`Arbitrate`、
  `ResolveSplitBrain`、`RecoverFrom`
- 查询：`Tags`、`Tip`、`Entries`、`ShardEntries`、`ObjectData`、`Read`、
  `CommitCursors`

## 验证

```sh
go test -race ./...
go vet ./...
```

测试覆盖：

- 计划内主备切换：关闭 Tag、前驱边界追平、提升后写入与反向复制；
- 断网强制提升：双分支分叉即时检出、零静默覆盖、胜方 A/胜方 B 两种仲裁；
- 多 Tag 场景：上一轮切换产生的新 Tag 上再次分叉，败方 Tag 被精确移除；
- 中断续传：多次限流复制后无重复条目、块数据与提交游标一致；
- 多对象条带事件与 Journal shard 查询；
- 共享 Tag 关闭边界冲突与兄弟 Tag 分叉的单元检测。
