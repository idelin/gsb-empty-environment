# txengine

零外部依赖的 Go Percolator 事务引擎，模块路径为
`prescreen.local/ps-771eb63f1d`，包名为 `txengine`。

引擎在 Data / Lock / Write 三个列族上实现多分片键值存储上的快照事务：

- 每个事务从中心单调 TSO 获取 `start_ts`；同步提交再从 TSO 获取 `commit_ts`。
- Prewrite 先写 Primary，再写所有 Secondary：Data 中保存按 `start_ts`
  版本化的未提交值，Lock 中保存 primary 指针、TTL、`min_commit_ts`、
  操作类型及完整键集合。
- 读请求遇到锁时执行完整 ResolveLock：查询 Primary 的提交/回滚记录；
  对 Async Commit，查询全部 Secondary 状态。
- 普通提交先写 Primary 的 Write 记录，再提交 Secondary。Primary 写完后
  协调者宕机也能由任意读者完成后续提交。
- Async Commit 的所有锁共享事务级 `min_commit_ts` 上界，最终
  `commit_ts = max(all min_commit_ts)`；只要全部 Prewrite 锁可见，任意
  读者即可完成事务。Primary 锁和提交记录同时丢失时，仍未丢失的完整
  Secondary 集合可恢复该事务。
- TTL 过期回滚和旧客户端延迟提交在同一引擎临界区内串行决策。回滚先写
  Write 列族的 rollback 记录，因此输掉竞争的延迟提交会返回
  `ErrTxnRolledBack`，不会复活数据。
- 若 Secondary 锁丢失但 Data 版本仍在，读者可根据同事务残留锁或 Primary
  提交记录补写缺失的 Write 记录。
- 读使用固定快照时间戳，只选择 `commit_ts <= start_ts` 的最新写记录；
  不读取其他事务未提交的 Data。

## 快速使用

```go
engine := txengine.NewMemoryEngine(8, txengine.WithTTL(3*time.Second))

txn, err := engine.Begin()
if err != nil {
    return err
}
if err := txn.Set("account/a", []byte("100")); err != nil {
    return err
}
if err := txn.Set("account/b", []byte("20")); err != nil {
    return err
}
err = txn.Commit()
```

指定 Primary 并显式 Prewrite：

```go
txn := engine.BeginTxn()
_ = txn.Set("a", []byte("A"))
_ = txn.Set("b", []byte("B"))
if err := txn.Prewrite("a"); err != nil {
    return err
}
if err := txn.Commit(); err != nil {
    return err
}
```

Async Commit：

```go
txn := engine.BeginTxn()
txn.SetAsyncCommit(true)
_ = txn.Set("a", []byte("A"))
_ = txn.Set("b", []byte("B"))
if err := txn.Prewrite("a"); err != nil {
    return err
}
// Commit 只同步提交 Primary；Secondary 由后续读或恢复流程惰性提交。
if err := txn.Commit(); err != nil {
    return err
}
```

也可以不调用 `Commit`：一次完整成功的 Async Commit Prewrite 即构成提交
决策，任意遇到 Secondary 锁的读者会计算最终提交时间并完成事务。

## 主要 API

- `NewEngine(store, opts...)` / `NewMemoryEngine(shards, opts...)`
- `Engine.Begin` / `BeginTxn` / `BeginAsync`
- `Engine.Get` / `GetValue` / `Put` / `Delete`
- `Engine.ResolveLock` / `ResolveAllLocks`
- `Txn.Get` / `Set` / `Delete` / `Prewrite` / `Commit` / `Rollback`
- `Txn.SetAsyncCommit` / `PrewriteAsync` / `CommitAsync`
- `MemoryStore` 实现 `Store`，可按完整键散列到多个 shard；`Batch`
  跨 shard 原子执行。

冲突与等待：

- 更晚的已提交 Write 记录返回 `ErrWriteConflict`。
- 未过期且不可解析的锁返回 `ErrLocked`。设置
  `WithLockWait(duration)` 后读和 Prewrite 会等待并在超时后返回
  `ErrLocked`。
- 过期锁由 ResolveLock 回滚并写 rollback 记录。

## 故障注入

`WithFaultHook` / `Engine.SetFaultHook` 可在协议边界注入错误。注入错误
会保留部分写入状态，用于模拟进程崩溃；正常存储错误会尽量清理当前事务
已写入的锁和 Data。

可用注入点包括：

- `FaultAfterDataWrite`、`FaultAfterLockWrite`
- `FaultAfterPrimaryCommit`
- `FaultBeforeSecondaryCommit`、`FaultAfterSecondaryCommit`
- `FaultBeforeRollback`、`FaultBeforeLockDelete`

测试覆盖 Primary 写完即崩溃、Secondary 锁丢失、Async Primary 丢失、
TTL 过期与延迟提交竞争、Async 全部 Secondary 恢复，以及并发读解析同一
事务的锁。

```sh
go test ./...
go test -race ./...
```
