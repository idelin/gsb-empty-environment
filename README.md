# BookKeeper-style Ledger Client and Bookie State Machine

零外部依赖的 Go 包，实现 Apache Pulsar/BookKeeper 风格 Ledger 的条带化写入、
Ensemble Change、严格单调 `LAC`、Fencing 接管与 Recovery Read。模块可直接导入：

```go
import bk "prescreen.local/ps-65c1a462ab"
```

## 核心模型

- **Ledger 元数据是分段历史**：每个 `Fragment` 记录 `[FirstEntryID, LastEntryID]`
  和该段固定的 `Ensemble`。Ensemble Change 只会在 `LAC+1` 处切段，已确认条目的
  历史映射永远不会被改写。
- **条带化路由**：Entry `id` 在所属 Fragment 的 `Ensemble` 内，从
  `(id % E)` 开始选择连续 `Qw` 台 Bookie，越过末尾后回绕。
- **LAC 只沿连续前缀推进**：某个 Entry 收到 `Qa` 个不同 Bookie 的确认后只是
  “单体已确认”；只有它之前的所有 Entry 都确认，Writer 才推进 LAC。乱序确认和
  重复确认都不会越过空洞。
- **Fencing 覆盖集**：接管者向最后一个 Ensemble 的 Bookie 发送
  `ReadLastAddConfirmed{Fence:true}`。至少 `E-Qw+1` 个 Fence 成功才允许接管，
  因为任意 `Qw` 写集必然与该覆盖集相交。
- **Recovery Read**：从所有 Fence 响应中的最大 LAC 之后逐条探测。读到的条目补写
  到完整 `Qw` 份；当同一个 id 有 `E-Qw+1` 个 Bookie 返回 `NoSuchEntry` 时，
  该 id 之前即为精确截断点，随后关闭并冻结 Ledger。

## 快速使用

```go
cfg, err := bk.NewConfig(4, 3, 2) // E=4, Qw=3, Qa=2
if err != nil {
    panic(err)
}

cluster := bk.NewCluster("b0", "b1", "b2", "b3", "b4", "b5")
w, err := cluster.CreateLedger(cfg, "b0", "b1", "b2", "b3")
if err != nil {
    panic(err)
}

id, err := w.Write([]byte("hello"))
if err != nil {
    panic(err)
}
fmt.Println("entry", id, "LAC", w.LAC()) // entry 0 LAC 0

// 模拟 b1 故障后再写：Writer 自动在 LAC+1 切段，用健康备用 Bookie 替换 b1，
// 并以原 entry id 重放所有在途未确认条目。
_ = cluster.SetBookieUp("b1", false)
_, _ = w.Write([]byte("world"))
fmt.Println(w.History()) // 两段精确的 Ensemble 历史

meta := w.Metadata()
_ = w.Close()

// 已关闭 Ledger 直接按历史分段读取。
r, err := cluster.OpenReader(meta)
if err != nil {
    panic(err)
}
data, _ := r.ReadEntry(0)
fmt.Println(string(data))
```

### 只读接管未关闭 Ledger

```go
meta := oldWriter.Metadata()          // 仍是 open 快照
r, err := cluster.OpenReader(meta)    // FENCE + Recovery Read + CLOSE
if err != nil {
    panic(err)
}
fmt.Println(r.LastEntryID(), r.LAC())

// 旧 Writer 不具备新 fence token，后续写入返回 ErrWriterFenced。
_, err = oldWriter.AddEntry([]byte("stale"))
fmt.Println(errors.Is(err, bk.ErrWriterFenced)) // true
```

## 手动确认（确定性测试）

`WriterOptions{ManualAcks:true}` 会先完成物理写入，但不把成功结果计入 LAC，直到
调用方按任意顺序交付确认。这用于精确验证乱序确认、重复确认和空洞等待：

```go
w, _ := cluster.CreateLedgerWithOptions(cfg, bk.WriterOptions{ManualAcks: true})
f0, _ := w.AddEntry([]byte("0"))
f1, _ := w.AddEntry([]byte("1"))

ws1, _ := w.PendingWriteSet(1)
_ = w.DeliverAck(1, ws1[0])
_ = w.DeliverAck(1, ws1[1])
// entry 1 单体已确认，但 entry 0 仍是空洞：LAC 不前进。

ws0, _ := w.PendingWriteSet(0)
_ = w.DeliverAck(0, ws0[0])
_ = w.DeliverAck(0, ws0[1])
// LAC 一次性推进到 1。

_ = f0.Wait()
_ = f1.Wait()
```

`WriteFuture` 只在条目进入 LAC 连续前缀时完成，而不是在单体收到 `Qa` 确认时完成。
因此 future 成功即代表该写入不可回滚。

## Bookie 状态机

`MemoryBookie` 是 `Bookie` 接口的参考实现，模拟以下存储侧规则：

- 按 `EntryID` 存储，允许乱序到达；
- `LAC` 只接受 Writer 捎带的值，绝不根据本地已有条目猜测；
- 相同 id、相同字节的重复写入幂等，不同字节返回 `ErrEntryConflict`；
- Fence 使用单调 `fenceToken`，旧 token 的写请求返回 `ErrFenced`；
- `CloseLedger` 冻结 `lastEntryID`，之后拒绝新写。

真实网络实现只需实现 `Bookie` 与 `BookieSet` 两个接口；Writer/Reader 的协议状态机
不需要修改。

## 验收场景

测试直接覆盖题目要求的四类验收：

| 测试 | 覆盖点 |
| --- | --- |
| `TestLACAdvancesStrictlyAcrossOutOfOrderAcks` | `(4,3,2)` 下 entry 1/2 先确认、entry 0 后确认，重复 ack 不计数，LAC 最后一次性推进；下一次写捎带新 LAC |
| `TestTwoEnsembleChangesPreserveExactFragmentHistory` | 连续两次中途 Ensemble Change；`[0,2]`、`[3,5]`、`[6,8]` 三段元数据与路由精确可读 |
| `TestConsecutiveChangesAtSameFirstUnconfirmedEntry` | LAC 尚未前进时连续两次故障，同一 `firstUnconfirmedEntryId` 原地替换当前段而不产生零长度历史 |
| `TestFenceBlocksOldWriterAndFreezesLedger` | Fence 后旧 Writer 立刻终止，所有写集与覆盖集相交，无法落盘 |
| `TestFenceRequiresCoverageSetAndCanRetry` | 少于 `E-Qw+1` 个 Fence 响应时拒绝接管；恢复 Bookie 后可用同一 token 重试 |
| `TestRecoveryReadFillsHalfWriteAndTruncatesAtHole` | 半写入条目补齐 `Qw` 份；遇到空洞精确截断，后续幽灵副本不可见 |
| `TestCloseTruncatesOnlyUnconfirmedTail` | Close 只丢弃 LAC 之后的未确认尾部，不破坏已确认前缀 |

运行：

```bash
go test ./... -count=1
go test -race ./...
go vet ./...
```

## 目录

- `metadata.go`：`(E,Qw,Qa)` 校验、条带化路由、Fragment 历史查询与切段。
- `bookie.go`：Bookie 内存状态机、Fence token、幂等写、关闭。
- `writer.go`：严格单调 EntryID/LAC、乱序确认、Ensemble Change 重放。
- `reader.go`：Fence 覆盖集、Recovery Read、补写与无脑裂关闭。
- `cluster.go`：内存 Bookie 集群、故障注入、Ledger 创建/接管入口。
