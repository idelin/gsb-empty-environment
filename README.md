# ReorderBuffer

一个零外部依赖的 Go 逻辑解码重排缓冲包，按 PostgreSQL `pgoutput` /
`ReorderBuffer` 的语义处理交错 WAL 变更、晚到子事务关联、事务内存上限和
复制槽水位。

包名与导入路径：

```go
import rb "prescreen.local/ps-b7c6f77f72"
```

## 快速开始

```go
// 测试/嵌入用内存块存储；生产可改用：
// fs, _ := rb.NewFileSpillStore("")
store := rb.NewMemorySpillStore()
rbuf, err := rb.New(rb.Config{
    WorkMem:           64 << 20, // logical_decoding_work_mem，0 表示不限制
    Store:             store,
    StartLSN:          0,
    ConfirmedFlushLSN: 0,
})
if err != nil {
    panic(err)
}
defer rbuf.Close()

// WAL 事件必须按物理记录顺序接入。
_ = rbuf.Change(rb.Change{
    XID: 10, LSN: 1000, Kind: rb.Insert, RelationID: 42,
    NewTuple: []byte("row"),
})
_ = rbuf.Assign(10, 20) // XLOG_XACT_ASSIGNMENT(parent=10, sub=20)
_ = rbuf.Commit(10, 1100)

if tx, ok, err := rbuf.Next(); err == nil && ok {
    for {
        ch, more, err := tx.Next()
        if err != nil || !more {
            break
        }
        _ = ch
    }
    // 也可用 changes, err := tx.Changes() 一次取完。
}
```

## 核心语义

### 交错事件与事务树

`Change` 可以在任意时刻创建事务；`Assign(parent, sub)` 把已经存在（甚至已经
产生变更、已经拥有后代）的 `SubXid` 整棵子树移动到父事务下，因此支持
“先变更、后 `XLOG_XACT_ASSIGNMENT`”的孤儿 `SubXid`，也支持重复挂载。

`SubAbort(sub)` 只删除以 `sub` 为根的子树，父事务、兄弟子事务及其变更全部
保留。`Abort(root)` 删除整个顶层事务树。两者都不产生输出，并回收内存段与
全部溢写块。`Commit(xid, commitLSN)` 会定位 `xid` 的顶层祖先；PostgreSQL
子事务没有独立提交记录，因此对子事务调用 `Commit` 等价于提交其根事务。
若提交树在剔除中止子事务后没有任何变更，则不制造空事务输出。

顶层事务提交后，父事务和所有未中止子事务的内存段、溢写段通过 k 路最小堆
归并，按 `(LSN, 全局接入序号)` 严格递增输出。接入序号只用于同 LSN 的稳定
排序。多个事务之间同样使用提交 LSN 最小堆，`Next()` 始终返回当前最小的
`CommitLSN`，因此输出流按 `COMMIT LSN` 串行化。

### 水位

- `ConfirmedFlushLSN`：只有 `commitLSN > ConfirmedFlushLSN` 的事务才会进入
  可发射队列。`SetConfirmedFlushLSN` 推进该水位时，会丢弃所有
  `commitLSN <= 新水位` 的待发事务及其溢写块；水位不允许回退。
- `RestartLSN`：取所有“仍可能需要重放”的最早变更 LSN 的最小值，包括：
  活跃事务/子事务的首条变更、已提交但尚未取出的待发事务、已取出但尚未消费
  完的事务，以及被提前 `Close` 的部分输出。没有这些约束时推进到
  `max(lastSeenLSN, ConfirmedFlushLSN)`。该值单调递增，绝不会越过活跃长事务
  的首条变更，因此崩溃重连不会漏读长事务前半段。

`OldestActiveLSN()` 单独暴露活跃事务（含未中止子事务）的最早首条变更。

### 内存硬上限与溢写

`Change.Size()` = 64 字节固定开销 + `OldTuple`/`NewTuple` 字节数。每次接入
变更前，缓冲会按最大内存事务优先（`container/heap` 最大堆）溢写，确保
`Stats().ActiveMemBytes` 与 `PeakActiveMemBytes` 不超过 `WorkMem`。单条变更
本身大于 `WorkMem` 时直接序列化到溢写块，不进入活跃内存。

提交时，事务的所有内存段和溢写段作为独立有序输入做 k 路归并；溢写块按记录
流式读取，不会把整个大事务重新物化进内存。块格式包含魔数、版本和逐记录
CRC32，损坏会返回 `ErrSpillCorrupt`。

`SpillStore` 是可注入接口：

```go
type SpillStore interface {
    Create() (SpillWriter, error)
    Open(id string) (io.ReadCloser, error)
    Delete(id string) error
}
```

- `MemorySpillStore`：测试/嵌入式虚拟块存储，带块数与字节数统计。
- `FileSpillStore`：真实临时文件溢写；空目录参数会通过 `os.MkdirTemp` 使用
  `TMPDIR` 创建专属目录，`Close` 回收。

## 主要 API

| API | 说明 |
| --- | --- |
| `New(Config) (*Buffer, error)` | 创建缓冲区 |
| `Change(Change) error` | 接入 INSERT/UPDATE/DELETE |
| `Assign(parent, sub) error` | 动态挂载或重新挂载子事务 |
| `Commit(xid, commitLSN) error` | 完成顶层事务树并进入发射队列 |
| `Abort(xid) error` | 丢弃整个顶层事务树 |
| `SubAbort(xid) error` | 仅丢弃指定子事务子树 |
| `Next() (*Committed, bool, error)` | 按提交 LSN 取下一个事务 |
| `Committed.Next/Changes/Close` | 流式或一次性消费变更 |
| `SetConfirmedFlushLSN(LSN) error` | 推进下游确认水位 |
| `RestartLSN/ConfirmedFlushLSN/OldestActiveLSN` | 水位查询 |
| `Stats() Stats` | 活跃内存、峰值、溢写块、待发/打开输出统计 |

## 约束

- `Buffer` 非并发安全；WAL 事件必须按物理记录 LSN 非递减顺序接入。
- 不支持 XID 回卷复用；一个 XID 在提交/中止后不应再次出现。
- 调用 `Next()` 后应消费或 `Close()` 返回的 `Committed`，否则溢写块会一直
  保留到 `Buffer.Close()`。
- 部分消费后 `Close()` 不推进 `ConfirmedFlushLSN`，并会把对应首条变更 LSN
  保留在 `RestartLSN` 水位中，保证可重放。

## 测试

```bash
go test ./...
go test -race ./...
go vet ./...
```

测试覆盖：

- 孤儿 `SubXid` 先变更、后 `Assign`，再与父事务按 LSN 归并；
- 多层嵌套子事务的 `SubAbort`：仅删除目标子树，保留父事务/兄弟；
- 多个事务乱序完成时仍按 `COMMIT LSN` 严格发射，父子变更内部保序；
- 子事务重新挂载到新父事务；
- 内存硬上限、最大事务优先溢写、超大变更直接溢写、流式回读一致性；
- 注入式块存储的创建/读取/删除配平与故障清理；
- `RestartLSN` 在子事务中止、长事务未提交、待发输出未消费时的精确推进；
- `ConfirmedFlushLSN` 的严格 `>` 过滤、断点丢弃与溢写块回收；
- `Abort`/`SubAbort` 零输出和全量资源清理。
