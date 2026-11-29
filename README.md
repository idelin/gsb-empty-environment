Redis Cluster 将键空间按 `CRC16(key) % 16384`（含 `{hash_tag}` 提取规则：仅取首个 `{` 与其后首个 `}` 之间的非空子串！）映射到 16384 个槽位，并在节点扩缩容时支持不停服的在线逐键迁移。在线迁移期间的状态机极易出现读写路由错乱或双主覆盖：1）`MIGRATING` 与 `IMPORTING` 双态路由规范：源节点标记槽位为 `MIGRATING -> target` 后，收到请求时若键仍在本地则直接执行；若键已迁走或不存在则**必须返回 `ASK <slot> <target>`**（绝不可返回 `MOVED`，否则客户端会永久刷错槽表把未迁移键也打到目标节点！）；对多键命令，只要部分键在本地、部分已迁走则必须返回 `TRYAGAIN`；2）目标节点标记槽位为 `IMPORTING <- source` 后，普通未带 `ASKING` 前置标记的请求必须拒绝并返回 `MOVED <slot> <source>`，只有紧跟在 `ASKING` 标记之后的**单次请求**才允许在 `IMPORTING` 槽位上直接读写（包含创建原本不存在的新键！）；3）迁移完成切换与 `configEpoch` 冲突仲裁：所有键迁移完毕后由目标节点提升 `configEpoch` 声明槽位归属并经 Gossip 广播，其他节点收到更高 `configEpoch` 的槽位声明时必须无条件覆盖本地旧映射并清除残留的 `MIGRATING`/`IMPORTING` 状态；若两个主节点因分区同时声明同一槽位且 `configEpoch` 相同，按字典序更小的 `nodeId` 触发 Epoch 自动递增打破平局；4）CRC16-CCITT（XModem 多项式 `0x1021`）与 `{}` Hash Tag 边界（如 `{}` 空标签不生效、`a{b}c{d}` 只取 `b`、`foo{bar` 无右括号取全串）。为分布式缓存控制面交付可导入的零外部依赖 Go Redis Cluster 槽位迁移与路由仲裁包。规则：1）精确实现 Redis Cluster `CRC16` 与 Hash Tag 槽位计算；2）实现节点级槽位迁移状态机、逐键原子迁移（含迁移中写入锁定/回滚）与严格的 `MOVED`/`ASK`/`ASKING`/`TRYAGAIN` 路由判定；3）实现 Gossip 槽表收敛、故障主从切换后的 `configEpoch` 仲裁及同 Epoch 平局决胜；4）提供多节点集群测试覆盖 Hash Tag 边界、迁移中单键/多键读写（`ASK` vs `MOVED` vs `TRYAGAIN`）、`ASKING` 单次有效隔离及分区恢复后 Epoch 收敛。

## 交付：`cluster` 包

可导入路径 `prescreen.local/ps-7e5d671716/cluster`，零外部依赖（仅标准库）。

- `cluster/crc16.go` — CRC16-CCITT（XModem，多项式 `0x1021`），与 Redis `crc16()` 完全一致。
- `cluster/slot.go` — `HashTag`（首个 `{` 与其后首个 `}` 之间的非空子串，否则取全串）与 `KeySlot = CRC16(tag) % 16384`。
- `cluster/node.go` — 节点：槽位表、`MIGRATING`/`IMPORTING` 状态、`configEpoch`/`currentEpoch`、键空间与分条写锁。
- `cluster/route.go` — `MOVED`/`ASK`/`TRYAGAIN` 重定向类型、`CROSSSLOT` 错误、命令模型与单次有效的 `Session.Asking()` 标记。
- `cluster/cluster.go` — 集群编排与 `Execute` 路由判定（迁移中键在本地→本地执行；已迁走/不存在→`ASK`；多键部分迁走→`TRYAGAIN`；`IMPORTING` 槽位无 `ASKING`→`MOVED` 回源）。
- `cluster/migrate.go` — `StartMigration`/`MigrateKey`（逐键原子迁移：分条锁阻塞并发写、目标拒绝时回滚恢复）/`MigrateSlot`/`FinishMigration`（目标提升 `configEpoch` 声明槽位并收敛）。
- `cluster/gossip.go` — Gossip 槽表收敛：更高 `configEpoch` 无条件覆盖并清除残留迁移状态；同 Epoch 冲突按字典序更小 `nodeId` 胜出、败方自动递增 Epoch；`Failover` 主从切换仲裁。

```go
c := cluster.NewCluster()
a := c.AddNode("aaaaaaaa", "127.0.0.1:7001")
b := c.AddNode("bbbbbbbb", "127.0.0.1:7002")
c.AssignSlots(a.ID(), 0, 8191)
c.AssignSlots(b.ID(), 8192, 16383)
c.GossipConverge()

slot := cluster.KeySlot("{user1000}.following")
c.StartMigration(slot, a.ID(), b.ID()) // a: MIGRATING, b: IMPORTING
c.MigrateSlot(slot)                    // 逐键原子迁移
c.FinishMigration(slot, b.ID())        // b 提升 configEpoch 并广播收敛

sess := &cluster.Session{}
sess.Asking() // 仅对下一条命令有效
rep, err := c.Execute(b.ID(), sess, cluster.Get("{user1000}.following"))
```

测试：`go test ./...`（覆盖 CRC16/Hash Tag 边界、迁移中 `ASK`/`MOVED`/`TRYAGAIN` 路由、`ASKING` 单次隔离、迁移写锁与回滚、Epoch 冲突平局决胜、分区恢复收敛）。
