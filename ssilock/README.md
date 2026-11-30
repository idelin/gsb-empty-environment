# ssilock：多粒度 SSI 谓词锁与安全快照引擎

零外部依赖的 Go 包，实现 PostgreSQL 风格的可串行化快照隔离（SSI）核心机制：
三级 `SIREAD` 谓词锁自动升级、全祖先链 `rw-antidependency` 探测、
`SxactGlobalXmin` 水印延迟回收、严格危险结构仲裁，以及
`READ ONLY DEFERRABLE` 安全快照协议。

导入路径：`prescreen.local/ps-15aee66046/ssilock`

## 快速上手

```go
e := ssilock.NewEngine(ssilock.Config{
    MaxTupleLocksPerPage: 16,
    MaxPageLocksPerRel:   128,
})

txn := e.Begin()
defer e.Abort(txn)

if err := e.ReadTuple(txn, relID, pageID, tupleID); err != nil { ... }
if err := e.WriteTuple(txn, relID, pageID, tupleID); err != nil {
    // errors.Is(err, ssilock.ErrSerializationFailure) -> SQLSTATE 40001
}
if err := e.Commit(txn); err != nil { ... }

// 大报表：零 SIREAD 分配、保证不被序列化中止
report := e.BeginReadOnlyDeferrable()
_ = e.ReadRelation(report, relID)
_ = e.Commit(report)
```

## 机制与代码映射

### 1. 三级谓词锁与原子升级（`locks.go`）

- 全局三张锁表 `tupleLocks / pageLocks / relLocks`，结构为
  `target -> set(holderTxnID)`，同时每个事务持有自己的存在集，二者由
  `CheckInvariants` 双向校验。
- 单事务在同一页的 Tuple 锁数量 `> MaxTupleLocksPerPage` 时，
  `escalateTupleToPageLocked` 在同一临界区内删除全部行锁并折叠为一个
  Page 锁；Page 锁数量 `> MaxPageLocksPerRel` 时
  `escalatePageToRelationLocked` 折叠为 Relation 锁。
- 粗粒度锁精确覆盖细粒度锁：持有 Page/Relation 锁后，更细的读不再
  分配任何新锁，升级时同步清理两张表，杜绝悬挂引用。

### 2. 全祖先链 rw 冲突探测（`conflicts.go`）

`WriteTuple` 依次合并 Tuple、Page、Relation 三级 holder
（`collectTupleHoldersLocked`），因此锁升级到任意粗粒度后写冲突都不会漏检。
每条 `reader -> writer` 边只在两事务并发时建立，并立即在边的两端
重新评估危险结构。

### 3. 水印延迟回收（`lifecycle.go`）

提交不释放锁。`SxactGlobalXmin` 为最老活跃事务的 `beginSeq`；
仅当已结束事务满足 `endSeq < xmin`（即不再与任何活跃事务并发）时，
`gcLocked` 才回收其全部锁、边和事务条目。这样
`T1 -rw-> T2 -rw-> T3` 跨提交边界的危险结构仍可被后续写入检出。

### 4. 危险结构与中止仲裁（`conflicts.go`）

`checkDangerLocked` 严格要求 pivot 同时具备入边与出边，且三个事务两两
并发。仲裁优先级：活跃读写 pivot → 活跃读写 T3（T3 已先提交时不可撤销，
回退中止 pivot）→ 活跃 pivot → 活跃 T1。安全快照事务永不在候选集中。

### 5. Abort 立即清理

`Abort` 与 SSI 内部中止都调用 `removeAllLocksLocked` +
`removeAllEdgesLocked`，从对端事务的邻接表中同步删除边并清空三级锁，
保证不会误伤仍在运行的事务，也不会泄漏内存。

### 6. READ ONLY DEFERRABLE（`lifecycle.go`）

`BeginReadOnlyDeferrable` 取快照后，只要存在活跃读写事务（潜在 pivot）
就通过 `sync.Cond` 阻塞等待；等待期间快照作废并循环重取
（`deferrableAttempts` 记录重取次数）。获得安全快照后：

- 所有读接口对该事务直接返回，零 `SIREAD` 分配；
- 不持有也不可能收到任何 rw 边，因此 100% 不会被序列化中止。

## 并发模型

引擎状态由单一 `sync.Mutex` 保护，条件变量等待始终在循环中重判谓词，
不存在嵌套加锁，因此无死锁/伪死锁；所有公开快照访问器也在同一把锁下
复制数据，可在事务运行期安全并发调用。测试以 `go test -race` 验证。

## 测试覆盖

- 阈值升级与覆盖语义、升级后 Page/Relation 祖先链冲突仍 100% 检出；
- 两节点写偏斜与三节点危险结构（含 T3 先提交、只读 T1 参与）；
- 提交锁延迟回收防漏检、非并发无冲突、Abort 清边不误杀；
- DEFERRABLE 等待/重取、安全快照零锁零中止；
- 屏障同步的高并发写偏斜（每对恰一个提交一个 40001）与混合负载竞态测试。
