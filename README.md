# rangelease

零外部依赖的 Go 内存引擎，用于演示分布式 NewSQL 存储层中的 Range
路由、严格不重叠租约、原子 Split/Merge、Closed Timestamp 写栅栏与
Follower Read 守卫。模块路径为 `prescreen.local/ps-b109b6af36`，包名为
`rangelease`。

## 快速开始

```go
import (
	"errors"
	"fmt"

	"prescreen.local/ps-b109b6af36"
)

e := rangelease.NewEngine("n1", "n2", "n3") // 初始 Range 覆盖 [MinKey,MaxKey)

_, _ = e.AcquireLease(1, "n1", 0, 1000)    // 半开区间 [Start, Expiration)
_, _ = e.Write(1, "n1", "k", []byte("v1"), 10)
_, _ = e.AdvanceClosedTimestamp(1, "n1", 20)

v, ok, err := e.FollowerRead(1, "n2", "k", 20)
fmt.Println(string(v), ok, err) // v1 true <nil>

_, _, err = e.FollowerRead(1, "n2", "k", 21)
fmt.Println(errors.Is(err, rangelease.ErrRedirectToLeaseholder)) // true

left, right, _ := e.Split(1, "m") // [MinKey,m) / [m,MaxKey)
_, _ = e.AdvanceClosedTimestamp(left.ID, "n1", 30)
_, _ = e.AdvanceClosedTimestamp(right.ID, "n1", 50)
merged, _ := e.Merge(left.ID, right.ID)
fmt.Println(merged.ClosedTS) // 30: Merge 取 min
```

## 核心不变量

- **全局路由表**：Range 始终按 `StartKey` 有序、无重叠、无缝隙，并且精确覆盖
  `[MinKey, MaxKey)`。所有查找使用二分搜索；Split/Merge 在提交前验证整张表。
- **租约防重叠**：不同副本的新租约必须满足
  `NewLease.Start >= PrevLease.Expiration`。区间是半开的，因此相等时边界可以
  紧邻但不能重叠。同一副本可在旧租约内续约；`TransferLease` 在交接点截断旧
  租约并安装新租约，二者不重叠。`TakeoverLease` 仅允许在旧租约过期后接管。
- **Transfer 写栅栏**：所有写、租约变更和结构变更由同一把引擎锁串行化。因此
  Transfer 获得锁时，之前所有写已经完成并进入 MVCC；Transfer 持锁期间新写
  无法进入，租约切换后才释放。
- **原子 Split**：`StartKey < splitKey < EndKey` 被严格校验。右侧新 Range
  获得原 Range 的租约副本、对应前缀的 MVCC 历史、完全相同的
  `ClosedTimestamp`、副本集和 Follower 进度。路由表、数据和右侧 ID 在同一次
  加锁中提交。
- **原子 Merge**：要求 `left.EndKey == right.StartKey`、路由表中物理相邻、
  副本集完全相同。MVCC 历史合并，`ClosedTimestamp` 取
  `min(left.ClosedTs, right.ClosedTs)`，Follower 本地进度也按保守值合并。
  若两侧租约持有人不同，则拒绝合并，避免合成一个无法安全表达的租约。
- **写时间戳栅栏**：一旦 `ClosedTS = Tc`，默认写入 `ts <= Tc` 会被推高到
  `Tc+1`，并通过返回值告知实际时间戳；`WriteStrict` 或
  `WriteOptions{RejectBelowClosed:true}` 返回
  `ErrWriteBelowClosedTimestamp`。实际写入时间戳还必须位于当前租约内。
- **Follower Read 守卫**：Follower 仅在
  `readTs <= local.ClosedTS` 且 `readTs <= local.AppliedTS` 时读取本地 MVCC
  历史快照。任一条件不满足都会返回 `ErrRedirectToLeaseholder`，调用方应回
  租约持有者读取。

## 主要 API

```go
func NewEngine(replicas ...ReplicaID) *Engine
func NewEngineWithReplicas(replicas []ReplicaID) *Engine

func (e *Engine) Ranges() []Range
func (e *Engine) Range(id RangeID) (Range, error)
func (e *Engine) FindRange(key Key) (Range, error)
func (e *Engine) FindRangeID(key Key) (RangeID, error)
func (e *Engine) Validate() error

func (e *Engine) AcquireLease(id RangeID, replica ReplicaID, start, expiration Timestamp) (Lease, error)
func (e *Engine) AcquireEpochLease(id RangeID, replica ReplicaID, start, expiration Timestamp, epoch uint64) (Lease, error)
func (e *Engine) RenewLease(id RangeID, replica ReplicaID, now, expiration Timestamp) (Lease, error)
func (e *Engine) TransferLease(id RangeID, from, to ReplicaID, at, expiration Timestamp) (Lease, error)
func (e *Engine) TakeoverLease(id RangeID, replica ReplicaID, now, expiration Timestamp) (Lease, error)
func (e *Engine) Leaseholder(id RangeID) (ReplicaID, bool, error)

func (e *Engine) Split(id RangeID, splitKey Key) (Range, Range, error)
func (e *Engine) SplitAt(splitKey Key) (Range, Range, error)
func (e *Engine) Merge(leftID, rightID RangeID) (Range, error)

func (e *Engine) Write(id RangeID, replica ReplicaID, key Key, value []byte, ts Timestamp) (Timestamp, error)
func (e *Engine) WriteStrict(id RangeID, replica ReplicaID, key Key, value []byte, ts Timestamp) (Timestamp, error)
func (e *Engine) Delete(id RangeID, replica ReplicaID, key Key, ts Timestamp) (Timestamp, error)
func (e *Engine) Put(key Key, value []byte, ts Timestamp) (Timestamp, error)

func (e *Engine) AdvanceClosedTimestamp(id RangeID, replica ReplicaID, ts Timestamp) (Timestamp, error)
func (e *Engine) Read(id RangeID, replica ReplicaID, key Key, readTs Timestamp) ([]byte, bool, error)
func (e *Engine) FollowerRead(id RangeID, replica ReplicaID, key Key, readTs Timestamp) ([]byte, bool, error)
func (e *Engine) ReadKey(key Key, replica ReplicaID, readTs Timestamp) ([]byte, bool, error)
```

`Timestamp` 是非负逻辑纳秒 `int64`。`Key` 是字符串别名，按 Go 字符串的字节
字典序排序。为保持键空间可比较，配置域为 `[MinKey, MaxKey)`，其中
`MinKey == ""`、`MaxKey == "\xff"`。

## 验证

```sh
go test ./...
go test -race ./...
go vet ./...
```

测试覆盖跨副本租约重叠、并发接管单赢家、Transfer 写栅栏、连续
Split/Merge 路由完整性、Split 的租约/MVCC/ClosedTimestamp 继承、Merge 取
最小 ClosedTimestamp、写时间戳推高与严格阻断、Follower 历史快照读和越界
重定向。
