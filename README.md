Kubernetes 依赖 etcd 的全局单调 64 位 `Revision(main, sub)` MVCC 语义与 Watch 流式事件追赶机制来维持全集群控制面最终一致，其底层索引（`KeyIndex` -> 多代 `Generation` 链表）与 `WatchableStore` 存在极易出错的边界：1）**多代生命周期（`CreateRevision`/`ModRevision`/`Version`）**：每次 `Put` 递增主版本号 `main`，若键当前不存在则开启新 `Generation`（`CreateRevision = ModRevision = rev`, `Version = 1`）；若存在则递增 `Version` 并更新 `ModRevision`；`Delete` 写入墓碑并终结当前 `Generation`，后续再 `Put` 同键必须开启全新 `Generation` 且 `Version` 从 `1` 重新计数！2）**事务原子批处理（`Txn(If/Then/Else)`）**：单个 `Txn` 内所有写操作共享同一个 `main` revision，按语句顺序分配递增 `sub` revision，若 `Txn` 包含多条修改同一键的操作，其 `If` 比较基于事务开始前快照，且对外产出的 Watch 事件保持严格 `(main, sub)` 顺序；3）**Watch 历史追赶与在线流无缝切换（Synced vs Unsynced Watchers）**：客户端指定 `startRevision` 创建前缀或范围 Watch 时，若 `startRevision <= compactedRevision`，必须立即发送 `Canceled=true, CompactRevision=compactedRevision` 终止该 Watcher；若 `compactedRevision < startRevision <= currentRevision`，先进入 `Unsynced` 追赶队列按 `(main, sub)` 升序回放历史增量事件，回放追平当前版本后无缝迁入 `Synced` 实时推送队列——整个过渡绝不可丢失事件、绝不可重复推送同一 `(main, sub)`、且绝不可乱序！4）**`Compact(rev)` 精确裁剪**：清理所有严格小于 `rev` 的已覆盖旧版本与已终结旧 `Generation` 墓碑，但绝不可删除在 `rev` 时刻仍然存活的最新版本！同时立即向所有滞后于 `rev` 的 `Unsynced` Watcher 发送 `Compacted` 取消通知。为云原生控制面存储交付可导入的零外部依赖 Go etcd 风格 MVCC 与 Watch 引擎包。规则：1）实现多代 `KeyIndex`、范围/前缀查询（支持历史 `atRevision` 读，若 `atRevision < compactedRevision` 报 `ErrCompacted`！）与原子 `Txn(Compare/Then/Else)`；2）实现支持单键、范围 `[key, rangeEnd)`、`PrevKV` 附带旧值、以及 `ProgressNotify` 的 `WatchableStore`（精确区分 `Unsynced` 历史追赶与 `Synced` 实时流无缝去重衔接！）；3）实现 `Compact(rev)` 安全裁剪（保留 `rev` 处存活版本，清理更老覆盖版与终结墓碑，触发滞后 Watcher 取消）与 Lease 租约批量到期级联删除（单个到期事件内全部键共享 `main` revision 并触发 Watch！）。验收覆盖删除重建新 `Generation` `Version` 归 1、`Txn` 同 `main` 多 `sub` 顺序、`Unsynced -> Synced` 并发写入下零丢零重保序、`Compact` 保留存活版并取消滞后 Watcher 及历史读 `ErrCompacted`。

## 实现：`mvcc` 包

零外部依赖（仅标准库），导入路径 `prescreen.local/ps-b48d158aa6/mvcc`。

```go
ws := mvcc.NewWatchableStore()
defer ws.Close()

// Watch：前缀 + 历史追赶 + PrevKV + 进度通知
stream := ws.NewWatchStream()
id := stream.Watch([]byte("/pods/"),
    mvcc.WithPrefix(),
    mvcc.WithStartRevision(1),
    mvcc.WithPrevKV(),
    mvcc.WithProgressNotify())
go func() {
    for resp := range stream.Chan() {
        // resp.Created / resp.Events / resp.Canceled / resp.CompactRevision
    }
}()
stream.RequestProgress(id) // 推送一条仅含当前 revision 的进度通知

// 原子事务：If 基于事务开始快照，Then 写共享 main、sub 递增
ws.Txn().
    If(mvcc.CompareVersion([]byte("/pods/a"), mvcc.CmpEqual, 0)).
    Then(mvcc.OpPut([]byte("/pods/a"), []byte("v1")),
         mvcc.OpPut([]byte("/pods/b"), []byte("v2"))).
    Else(mvcc.OpGet([]byte("/pods/a"))).
    Commit()

// 历史读与压缩
resp, _ := ws.Store.Range([]byte("/pods/"), mvcc.GetPrefixRangeEnd([]byte("/pods/")), 0, 3)
ws.Compact(3) // 保留 rev=3 处存活版本，取消滞后 Unsynced Watcher

// Lease：到期/撤销时级联删除，全部键共享一个 main revision 并触发 Watch
lid := ws.Store.GrantLease(time.Minute)
ws.Put([]byte("/pods/tmp"), []byte("v"), lid)
ws.RevokeLease(lid)
```

### 结构

- `mvcc/keyindex.go` — 多代 `KeyIndex`：`Generation` 链表、`put`/`tombstone`/`get(atRev)`、精确 `compact`
- `mvcc/index.go` — 有序 `treeIndex`（范围/前缀扫描）与 `GetPrefixRangeEnd`
- `mvcc/store.go` — `Store`：批处理 revision 分配、`Put`/`DeleteRange`/`Range(atRev)`/`Compact`、事件日志
- `mvcc/txn.go` — `Txn(If/Then/Else)`：比较基于开始快照；事务内写入后后续操作可见本事务写入（etcd `storeTxnWrite` 语义）
- `mvcc/watch.go` / `mvcc/watchable_store.go` — `WatchableStore`：`Unsynced` 追赶与 `Synced` 实时流在同一把锁下原子切换，零丢零重保序
- `mvcc/lease.go` — Lease 授予/续期/撤销/到期，级联删除共享 `main` revision

### 测试

```sh
go test -race ./mvcc/
```
