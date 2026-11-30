# pgmvcc

零外部依赖的 Go 包，实现 PostgreSQL 风格堆表的：

- 32 位回绕 `TransactionId` 算术（保留 `0/1/2`，正常 XID 从 `3` 循环到 `0xffffffff`）；
- `Snapshot(xmin, xmax, xip, curcid)`、CLOG 与 `MultiXact` 成员列表；
- 完整 `HeapTupleSatisfiesMVCC` 可见性判定；
- `VACUUM` / `VACUUM FREEZE` 扫描、行锁清理、冻结标记与 `relfrozenxid` / `relminmxid` 推进。

模块导入路径为 `prescreen.local/ps-c267afd331`，包名为 `pgmvcc`：

```go
import pgmvcc "prescreen.local/ps-c267afd331"
```

## XID 算术

```go
pgmvcc.XidPrecedes(0xfffffff0, 3) // true，跨越 0xffffffff -> 3
pgmvcc.XidAge(3, 0xfffffff0)      // 19
pgmvcc.XidPrecedes(pgmvcc.FrozenTransactionId, 0xffffffff) // true
pgmvcc.XidNext(0xffffffff)        // 3
```

普通 XID 使用模 `2^32` 半空间比较；恰好相差 `2^31` 的两个 XID 在环上无先后，两个方向都返回 `false`。特殊值按数值排序，并且 `Frozen(2)` 永远早于所有普通 XID。

## MVCC 可见性

```go
clog := pgmvcc.CLOGMap{
    10: pgmvcc.COMMITTED,
    20: pgmvcc.ABORTED,
}
snapshot := pgmvcc.NewSnapshot(3, 100, nil, 1)
header := pgmvcc.NewHeapTupleHeader(10, 20, 0, 0)

visible := pgmvcc.HeapTupleSatisfiesMVCC(&header, snapshot, clog, nil, nil)
```

`TransactionContext` 传入当前顶层 XID 与仍活跃的子事务 XID。CLOG 中标记为 `ABORTED` 的子事务写入不会被当作“本事务自写”而可见；本事务内插入、删除通过 `Cmin/Cmax` 与 `Snapshot.CurCID` 比较。仅行锁 `xmax`（`XMAX_IS_LOCK_ONLY`）不删除元组；`XMAX_IS_MULTI` 会展开成员列表，只有更新类成员（`ForUpdate` / `NoKeyUpdate`）可能删除元组，`Share` / `KeyShare` 持有者不影响可见性。

## VACUUM

```go
relation := &pgmvcc.HeapRelation{
    RelFrozenXid: 100,
    Tuples:       tuples,
}
result := pgmvcc.VacuumFreeze(relation, pgmvcc.VacuumOptions{
    OldestXmin:  400,
    FreezeLimit: 300,
}, clog, multiXacts)
```

扫描结果把元组分类为 `DEAD`、`RECENTLY_DEAD`、`LIVE`、`INSERT_IN_PROGRESS` 或 `DELETE_IN_PROGRESS`。`VACUUM FREEZE` 会：

- 删除 `DEAD` 元组；
- 对 `xmin < FreezeLimit` 的已提交元组写入 `XMIN_FROZEN` 并把 `xmin` 置为 `2`；
- 清理已中止或早于 `OldestXmin` 的仅锁 `xmax`，按需裁剪/重写 `MultiXact` 成员列表；
- 推进 `RelFrozenXid` 与 `RelMinMXid`，但不会越过任何未冻结存活元组的 `xmin`、活跃事务或仍被引用的 MultiXact。

`VacuumOptions.ActiveXids` / `ActiveMultiXacts` 可额外传入活跃事务作为强制水位栅栏。

## 验证

```sh
go test ./...
go test -race ./...
```

测试覆盖 XID 回绕、同事务 `cid` 可见性、子事务中止、MultiXact 锁+更新混合解析、VACUUM 清理/重写，以及 `0xfffffff0 -> 3` 回绕前后 `VACUUM FREEZE` 的可见性守恒。
