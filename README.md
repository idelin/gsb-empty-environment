Apache Cassandra 通过可调一致性级别（`ONE`/`QUORUM`/`LOCAL_QUORUM`/`EACH_QUORUM`/`ALL`）、基于列级时间戳的 Last-Write-Wins（含墓碑 `Tombstone` 与平局决胜）以及 **Blocking Read Repair（阻塞读修复）** 与 **Hinted Handoff（提示移交）** 在多数据中心拓扑下平衡可用性与一致性。实现协调者引擎有四处极易产生“幻读”或“已删数据复活”：1）单调阻塞读修复（Monotonic Blocking Read Repair, CASSANDRA-10726）：读请求先向 `R` 个副本（1 个全数据读 + `R-1` 个摘要读）发起查询；若摘要不匹配，协调者必须向所有参与副本拉取完整数据执行合并（按 `(timestamp, isTombstone, value)` 严格决胜：同时间戳下 Tombstone 胜过普通写、同类型按字节序较大者胜出），并在向客户端返回读结果**之前**，将最小差异补丁（Mutation）回写到落后副本并**等待足够的副本确认（满足该次读的 Consistency Level）**，防止后续另一次读看到被覆盖前的旧值打破单调读！2）`EACH_QUORUM` 与 `LOCAL_QUORUM` 多数据中心仲裁：`LOCAL_QUORUM` 仅统计本地 DC 法定人数，`EACH_QUORUM` 必须验证集群内**每一个 DC** 均达到各自法定人数（任一 DC 不足立即报错，绝不可用其他 DC 多余副本凑数！）；3）Hinted Handoff 过期窗口与墓碑防复活：写请求达到 CL 但个别副本宕机时，协调者为宕机副本本地暂存 Hint（受 `max_hint_window` 如 3 小时与单目标字节上限约束）；当宕机节点超过 `max_hint_window` 仍未恢复时停止记 Hint，且节点恢复后回放 Hint 必须跳过已过期超过 `gc_grace_seconds` 的旧写，防止覆盖已被 GC 的墓碑导致已删数据复活！4）`Speculative Retry` 尾延迟对冲读且不重复计数同一副本响应。为分布式存储协调层交付可导入的零外部依赖 Go Cassandra 风格多 DC 一致性与读修复包。规则：1）实现多 DC 副本放置、列级 `(timestamp, tombstone, value)` 确定性合并与全部五种 Consistency Level 仲裁校验；2）实现摘要读 -> 冲突检测 -> 全量合并 -> **阻塞等待 CL 确认的读修复**完整链路；3）实现带 `max_hint_window` 过期裁剪、容量上限与恢复幂等重放的 Hinted Handoff 队列；4）提供多 DC 模拟测试覆盖 `EACH_QUORUM` 跨 DC 不足拒写、同时间戳 Tombstone 胜出、阻塞读修复确保后续读单调一致及超窗 Hint 停止记录与防数据复活。

## 实现：`cassandra` 协调者包

零外部依赖（仅标准库）的多 DC Cassandra 风格协调层，位于 `cassandra/`，
导入路径 `prescreen.local/ps-6992ade046/cassandra`。

- `cell.go`：列级 LWW，严格按 `(timestamp, isTombstone, value)` 决胜
  （同时间戳墓碑胜、同类型按字节序大者胜）、最小差异 `DiffMutation` 与 FNV 摘要。
- `topology.go`：多 DC/机架拓扑与 NetworkTopologyStrategy 风格确定性副本放置。
- `consistency.go`：`ONE`/`QUORUM`/`LOCAL_QUORUM`/`EACH_QUORUM`/`ALL`
  仲裁；`EACH_QUORUM` 逐 DC 独立计票，`LOCAL_QUORUM` 忽略远端多余票数。
- `coordinator.go`、`coordinator_read.go`：摘要读 → 冲突检测 → 全量合并 →
  阻塞读修复（CASSANDRA-10726），修复在返回客户端前等待本次读 CL 确认；
  Speculative Retry 仅向未接触副本发对冲请求并按地址去重。
- `hints.go`：Hinted Handoff，含 `max_hint_window` 超窗停记、单目标字节
  配额、`gc_grace_seconds` 过期跳过与 LWW 幂等重放。
- `transport.go`、`clock.go`：可注入延迟/故障/宕机的内存传输与可推进假时钟。

运行：`go test ./... -race`（含 EACH_QUORUM 跨 DC 不足拒写、同时间戳墓碑
胜出、阻塞读修复单调一致、超窗停记 Hint 与防数据复活等场景）。
