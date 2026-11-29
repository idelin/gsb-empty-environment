Apache BookKeeper 为 Apache Pulsar 提供高吞吐分布式日志（Ledger）存储，其核心可靠性由三参数 `(E, Qw, Qa)`（Ensemble 规模、Write Quorum 写入副本数、Ack Quorum 确认副本数，`E >= Qw >= Qa`）、单写者 Fencing（防脑裂）与动态 Ensemble 片段切换共同保障。实现 Ledger 读写与恢复协议时有四处极其微妙的分布式边界：1）条带化放置与确认判定：Entry `eid` 写入从 `eid % E` 开始的连续 `Qw` 个 Bookie，仅当至少 `Qa` 个副本确认落盘且此前所有 `< eid` 的 Entry 均已确认时，才允许推进 `LAC`（Last Add Confirmed）；客户端随每次写请求把最新 `LAC` 捎带写入 Bookie；2）故障触发在线 Ensemble 切换（Ensemble Change）：当某个 Bookie 写入失败时，写者从 `firstUnconfirmedEntryId` 开始切出新 Fragment 替换故障 Bookie，将所有未确认 Entry 重写到新 Ensemble 并通过带版本号的 CAS 更新 Ledger 元数据（若元数据已被新接管者 Fence 或修改则本写者必须立即中止！）；3）严格 Ledger Fencing 与恢复读（Recovery）：新节点接管未关闭的 Ledger 时，必须向当前最后一个 Fragment 中足够多的 Bookie（满足与任意 `Qa` 集合必相交，即至少覆盖每个 Write Quorum 的 `Qw - Qa + 1` 个节点！）发送 `Fence` 标志读请求以阻断旧写者继续推进 `LAC`，再从最大已知 `LAC + 1` 开始逐条执行恢复读与补写（若至少一个 Bookie 返回数据则必须补齐至 `Qw` 份，若覆盖集合全部明确返回 `NoSuchEntry` 才可确认尾部结束），最后原子写入 `lastEntryId` 关闭 Ledger；4）损坏条目缺失判定：若某条恢复读因节点宕机既未读到数据又未凑齐 `Qw - Qa + 1` 个明确 `NoSuchEntry`，必须报错中止关闭，绝不可截断可能已向客户端确认的数据！为分布式日志引擎交付可导入的零外部依赖 Go BookKeeper Ledger 协议协调包。规则：1）实现带版本 CAS 的元数据存储、Bookie 节点抽象（支持 `AddEntry`/`ReadEntry`/`Fence`/`ReadLAC` 与故障注入）及 `(E, Qw, Qa)` 条带路由；2）实现写者并发流水线追加、有序 `LAC` 推进与 Bookie 故障触发的 Fragment Ensemble 切换；3）实现严格满足鸽巢交集原理（`Qw - Qa + 1`）的 Ledger Fencing、尾部逐条恢复补写与原子关闭；4）提供确定性多节点模拟测试覆盖旧写者被 Fence 后彻底无法提交新 `LAC`、Ensemble 切换后跨 Fragment 读一致性、不可判定尾部拒绝截断及恢复补齐。

## 交付：`bookkeeper` 包（零外部依赖）

导入路径：`prescreen.local/ps-2883f0ad71/bookkeeper`

| 文件 | 内容 |
| --- | --- |
| `bookkeeper/metadata.go` | 带版本号的 `LedgerMetadata`（OPEN → IN_RECOVERY → CLOSED + Fragment 列表）与 `MetadataStore` CAS 接口及内存实现 |
| `bookkeeper/bookie.go` | `Bookie` 抽象（`AddEntry`/`ReadEntry`/`Fence`/`ReadLAC`）、`RecoveryBookie`（绕过 Fence 的恢复写）与支持故障注入的 `SimBookie` |
| `bookkeeper/stripe.go` | `(E, Qw, Qa)` 条带路由：Entry `eid` → 从 `eid % E` 起连续 `Qw` 个 Bookie |
| `bookkeeper/writer.go` | 写者：并发流水线追加、有序 `LAC` 推进、LAC 捎带、Bookie 故障触发 Fragment Ensemble 切换（版本 CAS 失败即中止） |
| `bookkeeper/recovery.go` | 恢复：`Qw - Qa + 1` 鸽巢交集 Fencing、逐条恢复读并补齐至 `Qw` 份、不可判定尾部拒绝截断、原子关闭 |
| `bookkeeper/reader.go` | 跨 Fragment 一致性读取与集群 `LAC` 轮询 |

运行测试：`go test ./bookkeeper/ -count=1 -race`
