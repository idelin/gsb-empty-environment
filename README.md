# 边缘 CRDT 同步引擎

本模块提供仅依赖 Go 标准库的 `crdt` 包，用于多活边缘状态同步：

- `ORSet`：Observed-Remove Set。每次 `Add` 分配全局唯一 `Dot`；`Remove` 只墓碑化本地已观测的 Add 点，因此并发 Add 不会被旧 Remove 删除。
- `RGA`：Replicated Growable Array。插入形成以零 `Dot` 为根的树，同一锚点的子节点按 Lamport 时间戳降序、副本 ID 字典序升序、计数器升序定序，再以前序遍历得到全局一致的文本顺序。
- 两种结构都支持全量 `State`、按接收方 `VersionVector` 生成的 `Delta`、任意顺序/重复应用的 `MergeState`/`ApplyDelta`。
- 墓碑 GC 只会回收删除事件已被所有活跃副本版本向量覆盖的记录。GC 后保留紧凑的 retired-dot/Pruned 标记，防止延迟重复的旧 Add 或旧节点复活。RGA 还会保留被删节点作为结构锚点。

## 快速使用

```go
package main

import (
	"fmt"

	crdt "prescreen.local/ps-f7bb950eae"
)

func main() {
	left := crdt.NewORSet("edge-left")
	right := crdt.NewORSet("edge-right")

	left.Add("alice")
	left.Add("bob")
	_ = right.Merge(left)

	// 右侧只删除自己已观测的 bob 点；并发的新 Add 仍有不同 Dot。
	right.Remove("bob")
	left.Add("carol")
	_ = left.Merge(right)
	_ = right.Merge(left)
	fmt.Println(left.Values(), right.Values()) // [alice carol] [alice carol]

	// 传输时只需要对端上下文之后的增量。
	delta := left.Delta(right.Context())
	_ = right.ApplyDelta(delta)

	// active 必须包含当前所有活跃副本的版本向量。
	active := map[crdt.ReplicaID]crdt.VersionVector{
		left.ReplicaID():  left.Context(),
		right.ReplicaID(): right.Context(),
	}
	_ = right.GC(active)
}
```

RGA 使用示例：

```go
seq := crdt.NewRGA("edge-a")
_, _ = seq.Append("h")
_, _ = seq.Append("i")
_, _ = seq.Insert(1, "!") // h!i
_, _ = seq.Delete(2)      // h!
fmt.Println(seq.Text())
```

## 同步与 GC 约束

- 每个副本启动时必须使用唯一且稳定的 `ReplicaID`，同一 ID 不能由两个写入者同时使用。
- `Delta(since)` 假定 `since` 是对端已真实观察到的上下文；定期全量状态 anti-entropy 可从任意丢失或乱序中恢复。
- `GC(active)`/`PruneTombstones(active)` 的 `active` 必须包含全部活跃副本（包括本副本）的最新上下文。传入空集合不会执行任何回收。
- `Merge`/`MergeState`/`ApplyDelta` 都是交换、结合、幂等的 join 操作；重复、乱序和网络分区不会破坏最终一致性。

## 验证

```sh
go test ./...
go test -race ./...
```

测试覆盖并发 Add/Remove、RGA 同锚点并发定序、Delta 乱序重复、GC 安全门控与防复活，以及随机分区/随机拓扑下的状态与 Delta 收敛性质。
