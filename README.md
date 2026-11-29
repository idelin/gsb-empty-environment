Ceph RADOS 在 OSD 宕机、重启或集群 Epoch 变更后，每个 Placement Group（PG）必须先完成 **Peering（对等协商）** 才能恢复读写服务，确保绝不丢失任何曾向客户端确认（`size >= min_size`）的已提交对象写入。Peering 状态机是分布式存储中最易引发脑裂或误丢数据的核心算法：1）`PastIntervals` 历史区间与 `maybe_went_rw` 判定：遍历自 `last_epoch_clean` 以来的每个历史区间，只要某历史 Acting Set 满足 `len(acting) >= min_size` 且未全部确认失效，该区间就被标记为 `maybe_went_rw=true`（可能接收过已确认写入！）；当前主 OSD 必须联系到每一个 `maybe_went_rw` 历史区间中至少 `len(acting) - min_size + 1`（或排除已确认 `Down` 后有交集）的 OSD 收集其 `pg_info`（`last_update`、`last_complete`、`log_tail`），若任意一个 `maybe_went_rw` 区间的所有存活成员全部失联，PG 必须停留在 `DOWN` 状态阻塞读写，**绝不可强行 `ACTIVE` 造成已提交数据静默回滚**！2）权威日志选举（`choose_acting` & `find_best_info`）：在收集齐全部 `pg_info` 后，优先排除标记 `incomplete` 的副本，按 `last_update`（`(epoch, version)`）最高者选出权威日志（Authoritative Log），并在发现部分副本分叉（Divergent Log Entries：同版本号但 Epoch 更旧的未提交写！）时生成精确的回滚/重放列表（`Missing Set`）；3）`min_size` 激活门控与 `DEGRADED`/`UNDERSIZED` 状态区分：只有当当前 `Acting Set` 中完成日志同步（或处于可控 Recovery）的节点数 `>= min_size` 时才允许转为 `ACTIVE` 放行写请求；若存活副本数 `< min_size`（例如 3 副本 `min_size=2` 但仅剩 1 副本），PG 必须保持 `INACTIVE/PEERING` 拒绝新写！4）`last_epoch_started` 单调推进与回滚防御。为分布式对象存储交付可导入的零外部依赖 Go Ceph RADOS PG Peering 与权威日志合并包。规则：1）实现 `OSDMap` 多 Epoch 演进、`PastIntervals` 区间构建与 `maybe_went_rw` 交集覆盖校验；2）实现 `find_best_info` 权威日志选举、分叉日志（Divergent Entries）精确检测裁剪与各副本 `Missing Set` 计算；3）实现 `PG` 状态机（`Reset`/`GetInfo`/`GetLog`/`GetMissing`/`Active`/`Down`/`Undersized`）及 `min_size` 写门控；4）提供多故障场景测试覆盖 `maybe_went_rw` 区间全灭强制 `DOWN` 防丢数、分叉日志精准裁剪回滚、少数派 `< min_size` 拒写及失联旧主归队后的 `Missing Set` 补齐。

## 交付：`peering` 包（零外部依赖）

- `peering/eversion.go` — `EVersion`：`(epoch, version)` 二元组及全序比较。
- `peering/osdmap.go` — `OSDMap` 多 Epoch 演进；`BuildPastIntervals` 区间构建与 `maybe_went_rw` 判定；`CheckPastIntervalsCovered` 按 `len(acting)-min_size+1`（排除已确认 Down 后取交集）校验覆盖，未覆盖即阻塞。
- `peering/pglog.go` — `FindBestInfo` 权威日志选举（先排除 `incomplete`，再比 `last_update`/日志长度）；`MergeLog` 精确检测分叉条目（同版本号、旧 Epoch 的未提交写）并生成回滚/重放列表；`BuildMissing` 计算各副本 `Missing Set`。
- `peering/pg.go` — `PG` 状态机：`Reset`（拒绝回退 Epoch）/`GetInfo`/`GetLog`/`GetMissing`/`ChooseActing`/`Active`（`min_size` 激活门控）/`Down`/`Undersized`/`Degraded`/`CanWrite`，`last_epoch_started` 单调推进。
- `peering/pg_test.go` — 多故障场景：`maybe_went_rw` 区间全灭强制 `DOWN`、分叉日志精准裁剪、少数派拒写、失联旧主归队 `Missing Set` 补齐与分叉回滚、`incomplete` 副本选举排除、`last_epoch_started` 单调性。

```sh
go test ./peering/
```
