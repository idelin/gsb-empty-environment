多副本分布式 SQL 数据库（如 CockroachDB 架构）在没有原子钟的前提下实现可串行化快照隔离（SSI），核心依赖混合逻辑时钟（HLC）配合最大时钟偏差 `maxOffset`：当读事务遇到落在不确定区间 `(readTS, readTS + maxOffset]` 的已提交版本时必须触发不确定读重启或读刷新（Read Refresh），而遇到未提交写意图（Write Intent）时则需向写事务协调者发起 Push 仲裁并借助等待图（Wait-For Graph）检测分布式死锁。为分布式存储事务层交付零外部依赖 Go 可导入包。要求：1）实现单调混合逻辑时钟 HLC（`(wallTime, logical)`），遵循发送/接收推进规则并在对端时钟超前本机超过 `maxOffset` 时拒绝推进以防时钟跳跃污染；2）实现多版本键存储与写意图（`Intent`）管理：事务写入时先挂上指向 `TxnRecord(id, status, ts, priority)` 的写意图，支持 `PENDING`/`STAGING`/`COMMITTED`/`ABORTED` 四态及并发读遇到写意图时的状态解析（已提交意图按其最终 `commitTS` 可见并异步清理，已中止意图忽略，未决意图触发冲突仲裁）；3）实现不确定读与读刷新机制：当只读或读写事务在 `readTS` 读取键时，若发现存在 `readTS < verTS <= maxTS`（`maxTS = origTS + maxOffset`）且来自其他节点的已提交版本，必须将事务时间戳推高至 `verTS` 并执行读刷新校验（核对已读键集合在 `(oldReadTS, newReadTS]` 内无任何新写入；若无则刷新成功免重启，否则返回 `ErrReadWithinUncertaintyRetry`）；4）实现基于优先级的冲突 Push 与等待图死锁检测：高优先级事务可推高较低优先级未决写事务的 `commitTS`（若写事务已读过冲突键或处于 `STAGING` 不可推则强制中止低优先级方），等待时在 Wait-For Graph 中登记有向边并在检测到环路时确定性中止环内最低优先级事务（同优先级按 TxnID 字典序决胜）。单元测试须覆盖 HLC 偏差上限拒绝、不确定区间读刷新成功/失败双分支、写意图 Push 与多事务环路死锁打破。

## 包结构

零外部依赖（仅用 Go 标准库），`go test -race ./...` 全绿。

- `hlc` — 单调混合逻辑时钟。`hlc.Timestamp{WallTime, Logical}` 实现全序比较；`Clock.Now()` 走本地事件规则，`Clock.Observe(remote)` 走 HLC 接收合并规则，对端物理时钟超前本机超过 `maxOffset` 时返回 `hlc.ErrClockOffsetExceeded` 且不改变本地状态。支持 `hlc.WithWallClock` 注入确定性时钟。
- `txnstore` — 单进程建模的多副本事务层，每个事务携带协调者 `NodeID`、每个版本记录来源节点：
  - `Engine.BeginTxn(id, node, priority)` 建立 `TxnRecord`，状态机为 `PENDING → STAGING → COMMITTED` 或 `ABORTED`；
  - `Transaction.Put` 先挂指向 `TxnRecord` 的 `Intent`；`Get` 遇到外键意图时按记录状态解析（`COMMITTED` 按最终 `commitTS` 物化可见并异步/按需清理，`ABORTED` 直接忽略，未决则进入 Push 仲裁）；
  - 不确定读：仅对其他节点来源、落在 `(readTS, origTS+maxOffset]` 的已提交版本生效，推高时间戳至 `verTS` 并校验已读键集合，无新写则刷新成功，否则返回 `txnstore.ErrReadWithinUncertaintyRetry`；
  - Push 仲裁：高优先级安全推高写事务 `writeTS`；写事务已读过冲突键或处于 `STAGING` 时返回 `PushAbortError` 并强制中止；等待登记 Wait-For 有向边，DFS 检测环路，确定性牺牲环内最低优先级事务（同优先级取 TxnID 字典序最小），返回 `DeadlockError`。

## 快速上手

```go
clock := hlc.NewClock(500 * time.Millisecond)
eng := txnstore.NewEngine(txnstore.Config{MaxOffset: 500 * time.Millisecond, HLC: clock})

txn, _ := eng.BeginTxn("txn1", "node-1", 1)
_ = txn.Put(ctx, "k", []byte("v"))
_ = txn.Commit()
```

## 测试覆盖

- `hlc`：本地单调/逻辑计数、发送接收合并规则、`maxOffset` 边界接受与越界拒绝（拒绝不污染时钟状态）。
- `txnstore`：读刷新成功免重启 / 刷新失败返回重试错误 / 同节点版本不触发不确定 / 超出 `maxTS` 不触发；优先级 Push 推高 `writeTS`、`STAGING` 不可推强制中止、已读冲突键强制中止、低优先级等待；三事务 Wait-For 环路按优先级与 TxnID 字典序确定性打破；已提交意图异步清理。
