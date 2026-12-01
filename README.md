为无服务器函数计算平台实现可导入的 Go 实例池与自动扩缩容控制器包（零外部依赖），管理多租户函数的并发请求路由、预热池（Warm Pool）维持、冷启动合并（Request Coalescing）与防抖动缩容。每个函数配置单实例最大并发度（maxConcurrency）、最小常驻实例数、最大实例上限、冷启动耗时与缩容冷却窗口；控制面在请求到达时优先路由至负载最低且未满载的活跃实例，无可用槽位时从同规格预热池借用（若已预热）或触发新冷启动，并将突发到达的多个等待请求合并挂到在途冷启动实例的剩余并发槽位上，避免重复过度扩容（Thundering Herd）。缩容决策需综合滑动窗口峰值并发、冷却期与优雅排空（标记 Draining 后不再接新请求，待在途请求归零才回收，若期间突增流量允许将 Draining 实例安全转回 Active）。所有时间驱动通过注入时钟控制，通过确定性仿真测试验证突发流量零过度扩容、Draining 复用、配额上限强制及请求最终完成率守恒。

---

## 实现：`pool` 包

导入路径：`prescreen.local/ps-0c15a1d3e8/pool`，仅使用 Go 标准库（零外部依赖）。

### 核心 API

- `pool.NewManager(clock pool.Clock) *Manager`：创建多租户控制面；`Clock` 可注入 `pool.FakeClock`（确定性仿真）或 `pool.SystemClock`（生产）。
- `Manager.Register(pool.Config) error`：注册一个函数的池与策略。`Config` 含 `MaxConcurrency`、`MinInstances`、`MaxInstances`、`WarmPoolSize`、`ColdStartDuration`、`ScaleDownCooldown`、`PeakWindow`。
- `Manager.Submit(functionID, requestID string) (pool.Assignment, error)`：请求到达，按优先级放置：
  1. 负载最低且未满的 `Active` 实例（同负载按分配序号确定性打破平局）；
  2. 借用最老的 `Warm` 实例并提升为 `Active`；
  3. 突发时把仍有空闲槽的 `Draining` 实例安全转回 `Active`；
  4. 合并到在途（`target=Active`）冷启动实例的剩余并发槽（`PlacementCoalesced`）；
  5. 未达 `MaxInstances` 时触发新冷启动（`PlacementColdStart`）；
  6. 配额饱和则进入 FIFO 队列（`PlacementQueued`），槽位释放后自动派发。
- `Manager.Complete(functionID, requestID string) error`：运行时回报完成，释放槽位并驱动队列派发。
- `Manager.Tick() []pool.Event`：推进时间驱动状态机：冷启动就绪并把合并请求转为 `Running` → 回收零负载 `Draining` → 按 `WarmPoolSize` 补充预热池（受 `MaxInstances` 约束）→ 基于滑动窗口峰值与冷却期执行防抖动缩容（超额最空闲 `Active` 标记 `Draining`）。
- `Manager.NextDeadline()`、`Manager.Snapshot`、`Manager.Request`、`Manager.ListRequests`、`Manager.Events/DrainEvents`：仿真与可观测性支撑。

控制器不启动后台 goroutine；生产环境由调用方的定时器（如 `time.Ticker`）周期性调用 `Tick`。

### 状态机与不变量

- 实例状态：`Starting → Active ⇄ Draining → (回收删除)`；`Starting → Warm`（预热补充）；`Warm → Active`（借用）；`Draining → Active`（突增复用）。
- 硬不变量：任意时刻存活实例数 ≤ `MaxInstances`；每实例 `Load ≤ MaxConcurrency`；`Σ实例负载 == 处于 Running/Starting 的请求数`；所有已提交请求最终 `Completed`。

### 确定性仿真测试

`pool/sim_test.go` 提供离散事件仿真夹具（`FakeClock` + 事件队列 + 模拟运行时服务时长），`pool/pool_test.go` 覆盖：

- `TestBurstZeroOverProvisioning`：10 请求 / 单实例并发 4，恰好 3 个冷启动、7 个合并，实例数 = `ceil(N/MaxConcurrency)`。
- `TestDrainingReuse`：窗口滑动 + 冷却后标记 `Draining`，突发到达时同一实例转回 `Active` 吸收流量，随后再次排空回收。
- `TestQuotaCapEnforced`：20 请求、`MaxInstances=2`、`MaxConcurrency=4`：只创建 2 个实例，12 个请求排队，随完成逐个放行，全部完成且峰值实例数不超过配额。
- `TestRequestCompletionConservation` / `TestSimulationDeterministicReplay`：5 波共 35 请求、变服务时长的多波次仿真，断言 35/35 完成、所有不变量成立，并两次回放结果 `reflect.DeepEqual` 一致。
- 另有最少负载路由、预热借用与补充、滑动窗口防抖、冷却闸门、优雅排空等待在途、多租户隔离、配置校验、生命周期事件与 `ExampleManager_burstCoalescing`。

运行：

```bash
go test ./...            # 全部确定性测试
go test -race ./...      # 竞态检测
go test -cover ./pool/   # 覆盖率
```
