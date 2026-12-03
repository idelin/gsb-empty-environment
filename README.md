Kubernetes API Server 为防止单个失控控制器把整个集群控制面打挂，通过 API Priority and Fairness（APF）引入了 `FlowSchema` 与 `PriorityLevelConfiguration`，结合 Shuffle Sharding（随机洗牌分片隔离队列）和基于请求预期耗时座位宽度（Seat-Based Fair Queuing）实现精细化排队与借用。请为云原生控制面网关实现可导入的 Go APF 分类、分片排队与并发席位调度包（仅用标准库）。包需完整实现：1）多 `FlowSchema` 按 `MatchingPrecedence` 升序精确匹配请求主体、资源/非资源路径与命名空间，并计算流分辨标识（`FlowDistinguisher`）确定性映射至 `queues` 队列集合中的 `handSize` 个分片队列（选当前积压最轻队列）；2）实现虚拟时间推进的 Seat-Based Fair Queuing（支持不同 `workEstimate` 占用多席位、初始座位宽容与最大排队等待超限淘汰）；3）支持优先级之间闲置并发借用上限（`BorrowingLimitPercent` / `LendablePercent`）与高优先级抢占回收。通过单租户突发洪泛隔离、多席位大查询排队公平性与借用上限测试验证无饿死。

---

## 交付实现

本仓库在模块根目录提供 `package apf`（导入路径 `prescreen.local/ps-6ab5742fca`），并在 `apf/` 子目录提供等价的常规导入路径 `prescreen.local/ps-6ab5742fca/apf`（全部标识符类型别名/包装转发）。仅依赖 Go 标准库。

**文件结构**
- `doc.go`：包文档与算法语义说明。
- `types.go`：`FlowSchema`、`PolicyRule`、`Subject`、`ResourceRule`/`NonResourceRule`、`PriorityLevelConfig`、`QueuingConfig`、`Request`、事件/快照/统计与错误定义。
- `classify.go`：`Classifier`，按 `MatchingPrecedence`（同级按名称）升序首匹配；主体（User/Group/ServiceAccount）、资源规则（apiGroup/resource/verb/namespace）、非资源路径精确匹配并支持 `*`/`/*` 通配；`ByUser`/`ByNamespace` 计算 `FlowDistinguisher`。
- `sharding.go`：FNV-1a+splitMix64 确定性洗牌，`ShardSelector.HandFor` 返回 `handSize` 个互异分片，`SelectLightest` 在手中选积压最短分片（平局取最小下标）。
- `queue.go`：每优先级的分片 FIFO、座位宽度推导（`WorkEstimate/SeatQuantum` 向上取整 + `InitialSeats` 下限 + `MaxSeatsPerRequest` 上限）、seat-second 虚拟完工标签与候选选择。
- `scheduler.go`：`Scheduler` 虚拟时钟驱动（`Enqueue`/`Admit`/`Dispatch`/`Advance`/`Complete`）、席位账本、借用上限（`BorrowingCL = round(NominalSeats*BorrowingLimitPercent/100)`，可 >100；`LendableCL = round(NominalSeats*LendablePercent/100)`，0–100，仅出借闲置名义席位）、高优先级抢占回收低优先级借用租约并自动重排队。
- `apf_test.go`：完整行为测试；`apf/alias_test.go`：别名导入路径冒烟。

**运行验证**
```bash
go vet ./...
go test -count=1 ./...
go test -race -count=1 ./...
go test -v -run TestAPFTask ./...
```

**场景与测试对应**
- 单租户突发洪泛隔离：`TestAPFTaskSingleTenantFloodIsolation`（300 次洪泛，邪恶流仅落在其确定性 hand 的 4 个分片且每片 20 上限：88 准入/212 拒绝；善意租户 hand 与邪恶 hand 不相交，24 请求全部完成，最大排队 21ms）。
- 多席位大查询公平性：`TestAPFTaskMultiSeatLargeQueryFairness`（40ms 估算/10ms 量子 → 4 席位大查询；8 个 5ms 小查询虚拟标签更小，全部在 t≤5ms 派发，大查询恰在 t=10ms 取得 4 席位，运行期间 `SeatsInUse=4`，全部完成）。
- 借用上限与闲置出借：`TestAPFTaskBorrowingLimitCap`（借用峰值 1 ≤ BorrowingCL=1，总席位 ≤ 3）、`TestAPFTaskLendableCapKeepsDonorBound`（出借峰值 = LendableCL=2）、`TestAPFTaskBorrowOnlyIdleSeats`（捐赠方 3 个自有长请求占满后仅 1 个闲置席位可借，第三个借用者等待至释放）。
- 抢占回收与无饿死：`TestAPFTaskHighPriorityPreemptionReclaimsBorrowedSeats`（高优先级短请求在借用配额耗尽时抢占最低优先级借用者 3，受害者重排并在 t=10ms 重试成功，7 个请求全部完成，`Preemptions=1`）；`TestAPFTaskMaxQueueWaitEviction` 验证超时淘汰；`TestAPFTaskSchedulerConcurrent` 在 `-race` 下验证并发安全。

**网关接入要点**：每个入站请求构造 `apf.Request`（主体、目标维度、`WorkEstimate`），调用 `sched.Admit` 得到 `*apf.Handle`；网关按自身节拍调用 `sched.Advance(step)` 驱动虚拟时间（或设置 `Config.ManualCompletion` 并在真实处理结束后调用 `sched.Complete(id)`）；通过 `Handle.Info()`、`Scheduler.Snapshot()`、`Scheduler.Events()` 观测排队、席位与抢占。
