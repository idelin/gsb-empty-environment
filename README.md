# rediscluster — 零外部依赖的 Go Redis Cluster 路由与智能重定向包

`rediscluster` 是一个仅依赖 Go 标准库的进程内实现，精确复刻 Redis Cluster
在在线重分片（Resharding）期间的节点路由裁决与客户端智能重定向语义。

模块路径：`prescreen.local/ps-b30d0b72e9/rediscluster`

## 能力总览

- **CRC16 / Hash Tag**：CCITT CRC-16（多项式 `0x1021`，初值 0、不反射、不异或），
  按规范只取第一个 `{` 与其后第一个 `}` 之间的非空子串；`{}` 为空或无闭合括号时
  对整个键计算。
- **节点槽四态**：`OWNED` / `MIGRATING` / `IMPORTING` / `REMOTE`，覆盖
  单键（`GET`/`SET`）与多键（`MGET`/`MSET`）请求。
- **精确裁决**：`CROSSSLOT`、`TRYAGAIN`、`ASK`、`MOVED`，以及一次性 `ASKING`
  会话标志（命令读入即消费，无论成功失败都立即清除）。
- **智能客户端**：本地 16384 槽表；`MOVED` 永久更新，`ASK` 绝不污染槽表而只
  发送一次 `ASKING + 原命令`，`TRYAGAIN` 指数退避重试。
- **集群收敛**：`configEpoch` 严格递增仲裁、原子逐键 `MIGRATE`、完成后
  `SETSLOT NODE` 归属切换、半迁取消 `SETSLOT STABLE` 零丢失回滚、故障切换
  收敛与等纪元冲突的确定性仲裁。

## 包结构

| 文件 | 职责 |
| --- | --- |
| `crc16.go` | CRC-16 查表、`HashTag`、`Slot` |
| `errors.go` | `MovedError`/`AskError`/`ClusterDownError` 与哨兵错误 |
| `node.go` | `Node`、`Session`、四态路由、`ASKING`、单/多键命令、`SETSLOT` 原语 |
| `cluster.go` | 集群编排、迁移生命周期、纪元仲裁、故障切换 |
| `client.go` | 智能客户端槽表与重定向状态机 |

## 路由裁决规则

### 单键请求

| 节点槽状态 | 键在本地 | 裁决 |
| --- | --- | --- |
| `OWNED` | 任意 | 直接执行 |
| `MIGRATING` | 是 | 直接执行（就地读写） |
| `MIGRATING` | 否 | `ASK <slot> <dst>`，绝不返回 `MOVED` |
| `IMPORTING` | — | 无 `ASKING` 返回 `MOVED <slot> <src>`；有一次性 `ASKING` 才放行 |
| `REMOTE` | — | `MOVED <slot> <owner>` |

### 多键请求（MGET / MSET）

先校验全部键落在同一哈希槽，否则 `CROSSSLOT`。在 `MIGRATING` 槽上：

- 全部键本地存在 → 持节点锁原子执行；
- 部分本地、部分已迁走 → `TRYAGAIN`，客户端退避后重试；
- 全部已迁走 → `ASK` 到目标节点（仍需 `ASKING` 前缀）。

### 客户端状态机

- 收到 `MOVED`：永久刷新对应槽表项，后续请求直连新归属节点。
- 收到 `ASK`：槽表保持不变，仅对该目标节点建立一次性 `ASKING` 后重放原命令；
  下一次请求仍走旧表，重复同样的临时流程。
- 收到 `TRYAGAIN`：按 `MinBackoff` 起步、`MaxBackoff` 封顶的指数退避重试，
  总跳转次数受 `MaxRedirects` 约束。

## 快速上手

```go
cluster := rediscluster.NewCluster()
_ = cluster.AddNode(rediscluster.NewNode("127.0.0.1:7000"))
_ = cluster.AddNode(rediscluster.NewNode("127.0.0.1:7001"))
_ = cluster.AssignSlots()

client, _ := rediscluster.NewClient(cluster, rediscluster.ClientConfig{})
defer client.Close()

key := "{order:42}:profile"
slot := rediscluster.Slot(key)
src, dst := cluster.SlotOwner(slot), "127.0.0.1:7001"

_ = client.Set(key, "v1")
epoch, _ := cluster.BeginMigration(slot, src, dst) // MIGRATING / IMPORTING
_ = cluster.MigrateKey(slot, key)                  // 原子逐键搬运

// 客户端自动收到 ASK -> ASKING + GET，槽表不变
v, _ := client.Get(key)

_ = cluster.CompleteMigration(slot)                // SETSLOT NODE，epoch 收敛
_ = cluster.CancelMigration(slot)                  // 或中途 SETSLOT STABLE 回滚
```

## configEpoch 仲裁

- `ApplySlotAssignment` 只接受**严格更大**的 `configEpoch`，等/旧纪元以
  `ErrStaleEpoch` 拒绝，保证归属只向前演进并向全部节点原子广播。
- 两个节点独立故障切换产生相同纪元时，`ResolveEpochConflict` 分配一个更大的
  新纪元，并以节点 ID 字典序较大者确定性胜出，与消息到达顺序无关。
- `Failover` 在主节点仍持有 `MIGRATING` 槽时拒绝切换（`ErrMigrationInProgress`），
  避免迁移与故障切换交织造成脑裂。
- `CancelMigration` 把已搬到目标节点的槽内键全部搬回源节点，再清除
  `MIGRATING`/`IMPORTING` 标记，归属与纪元保持不变，数据零丢失。

## 测试与验证

```bash
go test -race -count=1 ./...
go test -cover ./...
go vet ./...
```

测试覆盖：空 `{}` 与多括号 Hash Tag 边界、CCITT 标准向量 `0x31C3`、
多键部分迁移 `TRYAGAIN`、目标节点无 `ASKING` 被 `MOVED` 拦截、客户端
`ASK` 不污染槽表、`MOVED` 永久收敛、`TRYAGAIN` 退避重试、迁移完成/取消
零丢失、纪元仲裁与故障切换，以及迁移流量并发 `-race` 压测。

---

## 附录：原始需求

Redis Cluster 将键空间按 `CRC16(hash_tag) % 16384` 划分为 16384 个槽，在不停服在线重分片（Resharding）期间，源节点将槽标记为 `MIGRATING -> dst`，目标节点将槽标记为 `IMPORTING <- src`，此时单键与多键请求的路由边界极易出现“读写撕裂”或误更新路由表：1）**Hash Tag 提取规范**：仅提取键中第一个 `{` 与其后第一个 `}` 之间的非空子串计算 `CRC16`（若 `{}` 之间为空则对整个键计算！）；2）**`MIGRATING` 源节点路由**：单键请求若键在本地存在则直接处理；若不存在则返回 `ASK <slot> <dst>`（绝不可返回 `MOVED`！）；多键请求（如 `MGET`/`MSET`）首先校验全部键属于同一哈希槽（否则报 `CROSSSLOT`），若全部键均在本地存在则原子执行，若部分在本地部分已迁走则返回 `TRYAGAIN` 令客户端重试，若全部已迁走则返回 `ASK`；3）**`IMPORTING` 目标节点保护**：在未收到 `ASKING` 一次性前缀标志前，目标节点对 `IMPORTING` 槽的任何常规命令必须返回 `MOVED <slot> <src>`（防止旧路由客户端直接写入尚未切换归属的新节点导致双写分叉！），只有紧跟 `ASKING` 的那一条命令才被放行执行并在执行后立刻清除 `ASKING` 标志；4）**集群配置纪元（`configEpoch`）与故障切换收敛**：槽归属变更须随更大 `configEpoch` 原子广播切换，迁移期间支持 `MIGRATE` 原子逐键搬运与完成后的 `SETSLOT NODE` 正式归属切换。
