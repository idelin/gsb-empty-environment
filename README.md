大型机房监控告警路由器在遭遇交换机或宿主机故障时，会在数秒内涌入成千上万条级联衍生告警与频繁起停的抖动（Flapping）告警，若缺乏基于物理/逻辑拓扑的父子抑制与状态滞回折叠，会瞬间淹没值班通道并掩盖真正根因。请为告警治理平台实现可导入的 Go 拓扑告警抑制与抖动折叠包（仅用标准库）。包需维护机房资源依赖有向无环图（机架/交换机 -> 宿主机 -> 容器/服务）及每告警实例的活跃状态：当上游父节点处于 Firing 态时自动抑制（Inhibit）所有传递下游衍生告警，父节点恢复后若下游仍未恢复则立即解除抑制并补发通知；同时为每个告警维护基于滑动时间窗口状态翻转率（指数加权或窗口计数）的 Flapping 滞回状态机（高于高阈值进入抖动抑制态、仅当翻转率跌破低阈值才解除），并与按标签匹配的静默窗口（Silence）和分组聚合窗口协同工作。通过级联断网风暴、先子后父乱序到达与高频抖动边界测试验证根因精准暴露与零漏报。

## 实现：`alertrouter` 包

纯标准库实现，位于 `alertrouter/`，可直接 `import` 后嵌入告警治理平台。

### 模块划分

- `topology.go`：资源依赖 DAG（机架/交换机 → 宿主机 → 容器/服务）。增量维护传递祖先闭包，`AddDependency` 带环检测（返回 `ErrCycle`），提供 `Ancestors`/`Descendants`/`Validate`。
- `alert.go`：`Alert`、`Notification`、`Notifier`（含线程安全的 `RecorderNotifier`）与路由观测事件、稳定 `Fingerprint`。
- `flap.go`：抖动检测器接口 `FlapDetector` 与两种实现——滑动窗口计数 `WindowFlapDetector`、指数加权 `EWMAFlapDetector`。统一双阈值滞回：`rate >= High` 进入抖动抑制，仅当 `rate <= Low` 才解除。
- `silence.go` / `control.go`：按标签匹配的静默窗口，支持等值与正则匹配器、显式时间窗、动态增删与到期自动失效。
- `engine.go`：核心路由引擎，维护每个指纹的活跃状态、抑制原因、通知标记与分组窗口；`sync.Mutex` 保证并发安全。

### 抑制优先级与协同语义

对每条活跃告警按固定优先级计算唯一抑制原因：

1. `flapping`：本告警翻转率处于抖动滞回态（最高优先，保证抖动折叠不被拓扑抑制掩盖）。
2. `silenced`：命中当前生效的 Silence 标签规则。
3. `inhibited`：任一传递祖先资源上存在 Firing 告警。
4. 否则可见，进入通知/分组路径。

关键保证：

- **传递抑制**：祖先链上任一层 Firing 都会抑制全部下游衍生告警，根因告警始终暴露在 `VisibleAlerts()` 中。
- **零漏报补发**：抑制解除瞬间，若告警仍 Firing，已首发过的立即重发通知；从未首发的（例如静默期内才出现）立即首发。
- **乱序安全**：每条告警处理后做全量重算，父告警晚于子告警到达也能立刻反向抑制。
- **分组聚合**：按 `GroupBy` 标签分组，`GroupWait` 首刷、`GroupInterval` 续刷；`NoGrouping` 可关闭窗口立即投递。被抑制告警自动移出分组，恢复后走立即补发。
- **时间可注入**：`Config.Now` 与 `ProcessAt`/`TickAt` 支持显式时间戳，窗口与滞回行为完全可测、可回放。

### 快速上手

```go
topo := alertrouter.NewTopology()
_ = topo.AddDependency("sw-core", "host-7")
_ = topo.AddDependency("host-7", "svc-billing")

engine, _ := alertrouter.NewEngine(alertrouter.Config{
    Topology:  topo,
    Notifier:  alertrouter.NotifierFunc(func(n alertrouter.Notification) { /* 发送 */ }),
    GroupWait: alertrouter.NoGrouping,
})
_ = engine.Process(alertrouter.Alert{
    Fingerprint: "svc-1",
    ResourceID:  "svc-billing",
    Status:      alertrouter.StatusFiring,
    Labels:      map[string]string{"alertname": "ServiceDown"},
    StartsAt:    time.Now(),
})
```

生产环境需周期性调用 `engine.Tick()`（如每秒一次），以驱动静默过期、抖动冷却与分组窗口刷出。

### 验证

`alertrouter/*_test.go` 覆盖：

- `TestCascadeStorm`：级联断网风暴，验证根因唯一暴露、分层抑制与恢复补发、独立子树不受影响。
- `TestOutOfOrderChildBeforeParent`：先子后父乱序到达与父恢复后的补发。
- `TestWindowFlapHysteresis` / `TestWindowFlapDetectorBoundary` / `TestEWMADetector`：高/低阈值边界（含等值语义）、滞回带不抖动解除、EWMA 冷却。
- `TestSilenceLifecycle`：正则/等值匹配、静默期零泄漏、到期与手动删除立即补发。
- `TestGroupingWindow`：分组等待与续刷窗口。
- `TestZeroMissInvariant`：大批量风暴下每个告警最终恰好一次 Firing 与一次 Resolved 投递。
- `TestValidationAndConcurrency`：输入校验与 `-race` 并发安全。

运行：

```sh
go vet ./...
go test ./... -race -count=1
```
