# slo — Multi-Window Multi-Burn-Rate SLO 评估与告警抑制包

零外部依赖（仅 Go 标准库）的可导入包，模块路径：

```go
import "prescreen.local/ps-d69247a44e/slo"
```

## 能力

- **分钟级环形桶**：`Store` 以 1 分钟 UTC 桶聚合 `Good/Total`，环形槽 + 分钟键索引；乱序延迟点在 `WithGrace` 宽限期内归并到正确历史桶（标记 `Late`），超期丢弃并累计 `StoreMetrics.PointsDroppedExpired / EventsDroppedExpired`。
- **双窗口燃烧率**：`EvaluateWindow` 在任意查询时刻按半开区间 `[now-window, now)` 精确求和，计算 `ErrorRate = Errors/Total` 与 `BurnRate = ErrorRate/(1-Target)`；零流量分母保护返回 0 且不产生 NaN。
- **MWMB 规则**：`Rule` 可包含多个 `WindowPair`（如 `5m/1h`、`30m/6h`、`6h/3d`，可用 `ClassicMultiWindowPairs()` 取经典阈值）。每个 pair 必须同时满足短窗、长窗燃烧率**严格大于**各自阈值，且长窗 `Total >= MinEvents` 才触发；一条规则任一对满足即触发。
- **告警生命周期**：`Engine` 维护 `pending -> firing -> resolved` 状态机：`PendingFor` 防抖（边界 `>=` 触发，抖动提前清除会重置 Pending）、`ResolveHold` 保持窗口（边界到期关闭，保持期内条件恢复直接回 Firing）。
- **严重度抑制**：同一 `service` 上存在更高级别（`Page > Ticket`）的 Firing 告警时，低级别 Firing 告警被标记 `Suppressed`（记录 `SuppressedBy` 指纹）；可通过 `WithSuppression(false)` 关闭。
- **静默匹配**：`SilenceBook` 支持 `=`、`!=`、`=~`、`!~` Matcher 与半开时间窗 `[StartsAt, EndsAt)`；静默是通知层处置，被静默的 Page 仍会抑制同服务 Ticket。
- **路由分组聚合**：`Router` 按路由树（Matcher 首匹配 + 子路由优先）与 `GroupBy` 标签把可通知告警聚合为 `RouteGroup`（含计数、最高严重度、排序后的告警），`MemoryNotifier` 可记录派发批次。
- **可注入时钟**：所有时间取自 `Clock`；仿真用 `NewVirtualClock` + `Advance`，包内除 `SystemClock` 外不读取墙钟。

## 快速示例

```go
clock := slo.NewVirtualClock(time.Date(2026, 12, 1, 10, 0, 0, 0, time.UTC))
engine := slo.NewEngine(clock, slo.WithSilenceBook(slo.NewSilenceBook()))

rule := &slo.Rule{
    ID: "checkout-page", Service: "checkout", Severity: slo.SeverityPage,
    Target: 0.999, PendingFor: 2 * time.Minute, ResolveHold: 3 * time.Minute,
    MinEvents: 1000,
    Pairs: slo.ClassicMultiWindowPairs(), // 5m/1h@14.4, 30m/6h@6, 6h/3d@1
}
if err := engine.AddRule(rule); err != nil { panic(err) }

// 按分钟写入指标点（clock 驱动宽限期判定）。
engine.Ingest("checkout", minute, total, good)
clock.Advance(time.Minute)
report := engine.Evaluate()
for _, group := range report.Groups { /* 已抑制/静默过滤后的可路由分组 */ }
```

完整可运行仿真见 `cmd/slosim`：

```bash
go run ./cmd/slosim
```

## 测试

```bash
go test ./...              # 22 个边界仿真/单元测试
go test -race ./...        # 竞态检测
go test -cover ./slo/      # 覆盖率
```

测试覆盖：零流量分母保护、燃烧率公式与严格阈值边界、宽限期精确边界与乱序补点重算、环形槽回绕驱逐、跨日/跨月（1 月 31 日 -> 2 月 1 日）窗口滑动、Pending 防抖与抖动重置、Resolved 保持/重触发/边界关闭、Page/Ticket 抑制时序、静默时间边界与 Matcher 算子、抑制与静默的四种精确组合、路由树分组聚合，以及一条 10 分钟端到端仿真和 3 天 4320 桶的经典 preset 规模验证。
