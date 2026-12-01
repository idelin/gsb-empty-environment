为分布式协调中间件实现可导入的 Go 多版本键值与租约监听引擎包（零外部依赖），提供全局单调 revision、原子 Compare-And-Swap 事务（If/Then/Else）、带 TTL 的 Lease 管理以及支持历史修订号回溯与前缀过滤的 Watch 事件流。每条键值记录保存 createRevision、modRevision、version 与绑定 leaseID；当 Lease 过期或被 Revoke 时，必须在单个新 revision 内原子删除所有关联键并按精确顺序向所有匹配 Watcher 推送 DELETE 事件，且确保同一租约的续约（KeepAlive）与过期驱逐严格互斥。Watcher 支持从任意历史 startRevision 启动：先回放 [startRevision, currentRevision] 期间未压缩的历史变更，再无缝衔接实时事件流且零丢失、零重复；若请求的 startRevision 已被 Compact 清理，立即返回 ErrCompacted 与当前压缩水位。通过高并发 -race 测试覆盖事务原子性、租约级联删除、历史回放切实时无漏事件及压缩边界拒绝。

## 实现

零外部依赖（仅 Go 标准库）的可导入包，包名 `mvkv`，模块路径
`prescreen.local/ps-9504ed00d2`。

- `engine.go`：引擎核心。单个 `sync.RWMutex` 保护全部状态；全局单调
  `rev`、按修订号索引的追加式 `history`、活跃键表 `kv`、租约表与
  watcher 注册表。
- `kv.go`：`Range/RangePrefix/Put/Delete/DeletePrefix`。每条记录保存
  `CreateRevision`、`ModRevision`、`Version` 与 `Lease`；revision 仅在
  实际发生状态变更时推进（与 etcd 一致）。
- `txn.go`：`Txn().If(...).Then(...).Else(...).Commit()` 原子事务。
  谓词支持 version/createRev/modRev/value/lease 上的 `==/!=/>/<`；
  整个命中分支在同一把写锁、同一个新 revision 内提交，分支预检失败时
  整体中止且不消耗 revision。
- `lease.go`：`Grant/KeepAlive/Revoke` 与单后台过期 goroutine。续约与
  驱逐都获取同一把写锁，因此对同一租约严格互斥；过期或 Revoke 时在
  单个新 revision 内按 key 字典序原子删除全部关联键并派发 DELETE。
- `watch.go`：`Watch` 支持精确匹配与 `WithPrefix` 前缀过滤、
  `WithStartRevision` 历史回溯。watcher 先于历史快照注册，配合
  `lastQueuedRev` 去重，保证 `[startRev, currentRev]` 回放与实时事件
  零丢失、零重复、按修订号有序；每个 watcher 独立有界队列与 pump
  goroutine，慢消费者不会阻塞引擎写锁。
- `compact.go`：`Compact(rev)` 丢弃 `<= rev` 的历史并提升压缩水位；
  `startRev <= CompactRevision` 的 Watch 立即返回 `*CompactionError`
  （`errors.Is(err, ErrCompacted)` 成立并携带当前水位）；水位越过在途
  watcher 的起始修订号时向其推送 compacted 终态。

## 测试

```sh
go test -race ./...
```

覆盖：CAS 单赢家与事务原子性（含 64 并发转账无撕裂写）、租约级联单
revision 删除与事件顺序、后台 TTL 过期、KeepAlive 与过期/Revoke 互斥
压测、历史回放无缝切实时（640 事件零漏零重 + 持续写入边界压测）、
压缩边界立即拒绝与在途 watcher 取消。`Example` 给出完整 API 用法。
