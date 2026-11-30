分布式缓存集群（如 Redis Cluster 架构）将键空间通过 CRC16 模 16384 划分为 16384 个哈希槽，支持 `{hash_tag}` 局部键共定位以及无停机在线槽迁移（源节点置 `MIGRATING`、目标节点置 `IMPORTING`）；在迁移窗口期内，客户端对单键与多键命令（`MGET`/`MSET`）的路由必须精确区分 `MOVED`（永久更新槽表）、`ASK`（单次临时转向且须在目标节点前导 `ASKING` 标记才放行 `IMPORTING` 槽）、`TRYAGAIN`（多键部分已迁出）与 `CROSSSLOT`（多键不在同一槽），同时在源/目标节点并发变更归属时靠全局单调 `configEpoch` 仲裁最终槽主权。为分布式缓存集群路由与控制面交付零外部依赖 Go 可导入包。要求：1）实现严格符合 Redis Cluster 规范的 CRC16-CCITT（多项式 `0x1021`、初值 0）与 `{hash_tag}` 提取规则（仅当第一个 `{` 之后存在 `}` 且两者之间至少包含 1 个字符时才对括号内子串求哈希，空 `{}` 不生效），并实现多键命令的同槽校验（跨槽立即返回 `CROSSSLOT`）；2）实现集群节点级在线槽迁移状态机：源节点处于 `MIGRATING(slot -> dst)` 时，键仍在本地则正常读写、键已迁出或不存在则返回 `ASK slot dstAddr`（多键命令若部分在本地部分已迁出必须返回 `TRYAGAIN`）；目标节点处于 `IMPORTING(slot <- src)` 时，仅当请求携带一次性 `ASKING` 上下文才允许执行，否则返回 `MOVED slot srcAddr`；3）实现原子单键迁移交接（`MigrateKey`）与槽所有权最终切换（`SetSlotNode`）：迁移完成源/目标双端提交新归属并递增 `configEpoch` 清除 `MIGRATING`/`IMPORTING` 状态，通过 Gossip/配置合并规则保证集群内所有节点按「更高 `configEpoch` 获胜」收敛到一致槽表而不出现双主分裂；4）实现内置智能客户端路由器，能自动跟随 `MOVED`（刷新本地槽缓存）、`ASK`（自动发 `ASKING` + 重试而不污染槽缓存）与 `TRYAGAIN`（有限次退避重试），并拦截重定向死循环（上限 16 跳）。单元测试须覆盖 `{}` 空标签与多括号边界、迁移中单键/多键 `ASK`/`TRYAGAIN`/`MOVED` 全分支、未带 `ASKING` 拒绝及 `configEpoch` 并发冲突收敛。

## 实现

零外部依赖的可导入包位于 `rediscluster/`（仅使用 Go 标准库）：

- `crc16.go` / `hashtag.go`：XMODEM CRC16-CCITT（多项式 `0x1021`、初值 0）、16384 槽映射、`{hash_tag}` 提取（空 `{}` 不生效）与多键同槽校验。
- `node.go`：节点键空间、`MIGRATING`/`IMPORTING` 状态机、一次性 `ASKING` 会话，以及 `MOVED`/`ASK`/`TRYAGAIN`/`CROSSSLOT` 全部分支。
- `cluster.go`：成员管理、`BeginSlotMigration`、原子 `MigrateKey`/`MigrateRemainingKeys`、`SetSlotNode` 双端提交并递增全局单调 `configEpoch`，以及「更高 epoch 获胜」的 Gossip 合并与收敛。
- `router.go`：智能客户端，自动处理 `MOVED`（刷新槽缓存）、`ASK`（带 `ASKING` 单次重试且不污染缓存）、`TRYAGAIN`（指数退避重试）与 16 跳重定向死循环保护。

### 快速上手

```go
cluster := rediscluster.NewCluster()
a := cluster.AddNode("node-a", "127.0.0.1:7001")
b := cluster.AddNode("node-b", "127.0.0.1:7002")
cluster.AssignSlots(a, rediscluster.AllSlots()) // 或自定义槽位

router := rediscluster.NewRouter(cluster)
_ = router.Set("{user:1}.name", "alice")

// 在线迁移：MIGRATING/IMPORTING -> 原子搬键 -> SetSlotNode 切换主权
slot := rediscluster.HashSlot("{user:1}.name")
if _, _, err := cluster.MigrateSlot(slot, a, b); err != nil { /* ... */ }
cluster.GossipTick() // 全量 anti-entropy，按更高 configEpoch 收敛
```

### 测试

```sh
go test ./...
go test -race ./...
```
