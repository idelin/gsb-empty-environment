# KRaft KIP-853 voter membership and snapshot state machine

零外部依赖的 Go 包，按 KIP-853 的即时配置语义模拟 Kafka KRaft 控制器法定人数，覆盖动态投票者变更、单未提交变更门控、Observer 追赶、Leader 自移除、Epoch 投票与快照恢复。

```go
import kraft "prescreen.local/ps-11e26920d7"
```

## 安全语义

- **即时配置激活**：`VotersRecord` 一旦追加到日志就进入 `ActiveVoters()`，即使 `LatestVoterOffset() > HighWatermark()`。后续法定人数立即使用新集合。
- **单未提交成员变更**：存在未提交 `VotersRecord` 时，`AddVoter`/`RemoveVoter` 返回 `UNSTABLE_VOTER_SET`，不会并发叠加两个成员变更。
- **追赶门控**：`AddVoter` 只接受当前 Epoch 内持续上报、且复制偏移落后不超过 `CaughtUpThreshold` 的 Observer。
- **Leader 自移除**：移除当前 Leader 后，它继续服务复制，直到新投票者集合把删除记录推进到 `highWatermark >= removeOffset`；随后进入 `RoleResigned`，拒绝新写并置位 `ElectionPending()`。
- **Epoch 防护**：低于本地 Epoch 的投票或追加请求返回 `STALE_EPOCH`；非活动投票者的投票、Leader 请求也会被拒绝。
- **快照配置固化**：快照只覆盖已提交前缀，并在头部携带该偏移处有效的最新已提交 `VotersRecord`。落后节点安装快照时在锁内一次性替换日志与配置，丢弃不匹配的旧后缀。

## 快速开始

```go
package main

import (
	"fmt"

	kraft "prescreen.local/ps-11e26920d7"
)

func main() {
	sim := kraft.NewSimulator(
		kraft.NewVoterSet(1, 2, 3),
		kraft.WithCaughtUpThreshold(0),
	)
	if _, err := sim.Elect(1); err != nil {
		panic(err)
	}
	if err := sim.AddObserver(4); err != nil {
		panic(err)
	}
	if _, err := sim.Append([]byte("state")); err != nil {
		panic(err)
	}
	offset, err := sim.AddVoter(4)
	if err != nil {
		panic(err)
	}

	leader, _ := sim.Node(1)
	fmt.Println(offset, leader.ActiveVoters(), leader.CommittedVoters())

	snapshot, err := leader.CreateSnapshot([]byte("application-state"))
	if err != nil {
		panic(err)
	}
	restored, err := kraft.NewReplicaFromSnapshot(2, snapshot)
	if err != nil {
		panic(err)
	}
	fmt.Println(restored.ActiveVoters(), restored.LogStart(), restored.LogEnd())
}
```

移除当前 Leader：

```go
removeOffset, err := sim.RemoveVoter(1) // 1 是当前 Leader
oldLeader, _ := sim.Node(1)

fmt.Println(oldLeader.Role() == kraft.RoleResigned) // true
fmt.Println(oldLeader.ElectionPending())            // true
fmt.Println(oldLeader.HighWatermark() >= removeOffset)

_, err = oldLeader.Append([]byte("must-fail")) // RESIGNED
_, err = sim.Elect(2)                          // 触发下一次选举
```

## API 入口

`Replica` 是底层节点状态机，可单独接入自定义传输：

- `StartElection`、`ElectionRequest`、`HandleVote`、`RecordVote`：Epoch 投票。
- `BuildAppendEntries`、`HandleAppend`、`HandleAppendResponse`：日志复制、冲突回退与提交水位推进。
- `Observe`、`AddVoter`、`RemoveVoter`：Observer 追赶与单成员变更。
- `CreateSnapshot`、`CreateSnapshotAt`、`InstallSnapshot`：配置快照与恢复。
- `ActiveVoters`、`CommittedVoters`、`LatestVoterOffset`、`HighWatermark`：状态观测。

`Simulator` 提供确定性的多节点模拟：

- `Elect`、`Append`、`AddObserver`、`AddVoter`、`RemoveVoter`。
- `SetReachable`：隔离节点，测试落后、失联与法定人数变化。
- `Settle`、`Step`：显式推进复制轮次。
- `InstallLeaderSnapshot`、`InstallSnapshotFrom`：快照安装与日志追赶。

## 错误码

错误同时支持 `errors.Is` 和 `ErrorCodeOf`：

```go
_, err := leader.AddVoter(5)
if kraft.ErrorCodeOf(err) == kraft.CodeUnstableVoterSet {
	// UNSTABLE_VOTER_SET
}
```

主要代码包括 `UNSTABLE_VOTER_SET`、`VOTER_NOT_CAUGHT_UP`、`RESIGNED`、`RESIGNING`、`STALE_EPOCH`、`VOTER_NOT_ELIGIBLE`、`STALE_SNAPSHOT` 与 `SNAPSHOT_MISMATCH`。

## 边界

- 状态与日志在内存中，不包含磁盘 WAL、网络 RPC 或 Kafka wire protocol 编码。
- `AddVoter` 成功表示 Leader 已接受并追加记录；若无法形成新集合多数派，记录保持未提交并由门控阻止下一次变更。
- 快照以单次加锁的值替换实现原子安装；匹配快照点的本地日志后缀会保留，不匹配的未提交后缀会被丢弃。

## 验证

```bash
go test ./... -count=1
go test -race ./...
go vet ./...
```

测试覆盖并发成员变更拒绝、落后 Observer 拦截、Leader 自移除无脑裂、旧 Epoch 请求拦截、重新选举后的复制追赶、快照配置恢复与冲突日志截断。
