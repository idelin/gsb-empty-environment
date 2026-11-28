# MVCC + SSI 事务引擎

零外部依赖的 Go 内存事务引擎。读写使用固定快照，写写冲突遵循先提交者胜出，
读操作不阻塞写操作；SSI 通过 `SIREAD` 行/范围谓词锁追踪
`rw-antidependency`，并在危险结构首次可判定时中止或拒绝事务提交。

```go
package main

import (
	"errors"
	"fmt"

	mvcc "prescreen.local/ps-df6c7bcb3e"
)

func main() {
	db := mvcc.NewDB()
	defer db.Close()

	seed := db.Begin()
	_ = seed.Put("x", "100")
	_ = seed.Put("y", "100")
	_ = seed.Commit()

	t1, t2 := db.Begin(), db.Begin()
	_, _ = t1.Get("x")
	_, _ = t2.Get("y")
	_ = t1.Put("y", "90")
	_ = t2.Put("x", "90")

	err1 := t1.Commit()
	err2 := t2.Commit()
	if errors.Is(err1, mvcc.ErrSerializationFailure) ||
		errors.Is(err2, mvcc.ErrSerializationFailure) {
		fmt.Println("write skew rejected")
	}
}
```

## 快速 API

| 操作 | API |
| --- | --- |
| 创建数据库 | `NewDB()`、`NewEngine()`、`New()` |
| 开始事务 | `DB.Begin()`、`DB.BeginTx()`、`DB.BeginReadOnly()`、`DB.BeginWithOptions()` |
| 点读 | `Txn.Get(key)`、`Txn.Read(key)` |
| 范围读 | `Txn.Scan(start, end)`、`Txn.ScanAll()`、`Txn.ScanPrefix(prefix)` |
| 写入 | `Txn.Put`、`Txn.Insert`、`Txn.Update`、`Txn.Delete` |
| 结束 | `Txn.Commit()`、`Txn.Abort()`、`Txn.Rollback()` |
| 诊断 | `Txn.Info()`、`DB.TxInfo(id)`、`DB.Conflicts(id)`、`DB.Stats()` |
| GC | `DB.GC()`、`DB.Vacuum()`、`DB.SafeSnapshotSeq()` |

`Scan(start, end)` 使用半开区间 `[start, end)`，按 key 字典序返回。值类型为
`any`；`[]byte` 在存储和读取边界都会复制。

## 隔离与 SSI

1. **MVCC 与快照**：每个 key 维护版本链。事务在 `Begin` 时固定
   `Snapshot{XMin, XMax, Active, MaxCommitSeq}`；提交版本仅在
   `commitSeq <= MaxCommitSeq` 时可见。提交按单调 `commitSeq` 排序。
2. **先提交者胜出**：写入先预留 key。其他并发写者立即得到
   `ErrWriteConflict` 并回滚；若 key 已被快照之后的提交修改，旧快照写者也会
   被拒绝，避免丢失更新。
3. **SIREAD 谓词锁**：`Get` 获取行级点锁（即使 key 不存在），`Scan` 获取
   半开区间范围锁（即使结果为空）。空范围锁仍会匹配未来落入区间的插入，
   因此可捕获幻读产生的 `rw` 边。
4. **双向建边**：读先发生时，写操作扫描所有保留的 `SIREAD` 锁；写先发生时，
   读操作扫描写历史。两种顺序都会建立 `reader --rw--> writer`。
5. **危险结构**：检测 `T1 --rw--> T2 --rw--> T3`，要求 `T3` 已提交或正在
   提交且为三者中最先提交者。优先中止活跃 pivot `T2`；若 `T2` 已提交，则中止
   活跃的 `T1`；若只能阻止 `T3`，则拒绝其提交。被中止事务的可见写全部回滚。
6. **只读事务**：只读事务也会保留 `SIREAD` 锁并参与图检测，避免三事务只读
   异常被漏检；显式只读事务使用 `BeginReadOnly()` 或 `TxnOptions{ReadOnly:true}`。
7. **安全 GC**：已提交事务的 `SIREAD` 锁、冲突边及写历史会一直保留，直到不存在
   `MaxCommitSeq < 该事务 commitSeq` 的活跃快照。满足条件后 `GC` 清理由这些
   旧事务持有的锁和边，并推进 `SafeSnapshotSeq`。

## 错误

- `ErrSerializationFailure`：SSI 危险结构导致的回滚/提交拒绝。
- `ErrWriteConflict`：写写冲突或快照之后已有提交造成的陈旧写。
- `ErrKeyNotFound` / `ErrKeyExists`：点读、更新、删除或唯一插入失败。
- `ErrTransactionAborted` / `ErrTransactionCommitted` / `ErrClosed`。
- `ErrReadOnly` / `ErrNilValue` / `ErrTypeMismatch`。

所有错误都支持 `errors.Is`。

## 测试

```sh
go test -race ./...
```

测试覆盖快照可见性、先提交者胜出、两账户写偏斜、三事务只读异常、空范围幻读、
提交后 `SIREAD` 锁延迟回收、陈旧写拒绝，以及固定种子的随机并发调度串行化
重放校验。

## 边界

- 引擎为纯内存实现，不提供持久化、WAL 或多节点复制。
- 所有操作由数据库级互斥锁串行化；读不会被写阻塞，但单次 API 调用本身是原子的。
- 值以 `any` 保存；字符串、数字与 `[]byte` 均可使用。
- 版本链不会自动压缩；安全 GC 针对 `SIREAD` 锁、冲突边和写历史，不删除历史版本。
