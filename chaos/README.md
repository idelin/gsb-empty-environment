# chaos — 故障实验编排与安全围栏引擎

零外部依赖（仅 Go 标准库）的可导入包，模块路径：

```go
import "prescreen.local/ps-4186be676a/chaos"
```

## 能力总览

- **声明式计划** `chaos.Plan`：目标选择器 `Selector`（服务/标签/AZ/显式 ID）、
  注入动作 `Action`（`latency` 延迟、`loss` 丢包、`isolate_node` 节点隔离，
  支持扩展动作类型）、持续时长 `Duration` 与稳态探针 `Probe`。
- **多层硬护栏**（执行前强制核验，违规即拒绝且绝不调用注入钩子）：
  - 影响实例占比 `GuardrailConfig.MaxBlastRadiusPercent`（分母为目录总实例数，边界值允许）；
  - 同一服务被破坏的可用区数不超过 `MaxAZsPerService`（默认 1）；
  - 受保护核心标签 `ProtectedLabels`（键→封禁值列表；值列表为空表示键存在即保护）绝对不可选中；
  - 选择器解析为空 / 未知 ID 同样拦截。
- **全局互斥围栏** `Coordinator`：`Engine` 内的全局互斥登记保证两个并发实验
  不得共享目标 ID 集合或同一故障域（`Target.FaultDomain` 显式指定，缺省按
  `service/az` 派生）。可通过 `WithCoordinator` 在多个 Engine 间共享同一围栏。
- **执行期控制**：固定周期评估稳态探针，连续失败达到 `FailureThreshold` 触发中止；
  支持计划级 `KillSwitch <-chan struct{}` 与引擎级 `Engine.Kill()` 紧急停止；
  父 context 取消也会安全中止。
- **逆序幂等恢复**：所有“已生效”的 `(目标, 动作)` 注入按注入序号逆序调用
  `Hook.Rollback(ctx, target, action, idempotencyKey)`；同一注入的重试复用稳定
  幂等键，指数退避（`RollbackConfig.BackoffBase * Factor^(n-1)`，封顶 `BackoffMax`），
  整个回滚阶段受严格 `RollbackConfig.Timeout` 约束（回滚上下文独立于调用方，
  保证恢复必达）。最终失败/超时未恢复的目标进入 `RunResult.Dirty` 与
  `Engine.DirtyTargets()` 残留脏目标清单。
- **可审计账本** `Ledger`：每次 Run 生成 append-only、SHA-256 哈希链事件流
  （计划接收、解析、护栏判定、租约、逐次注入/探针/回滚尝试/失败/脏目标/结束），
  `Ledger.Verify()` 可校验完整性；`WithLedgerSink` 可导出 JSONL。无论正常结束、
  探针阈值中止、Kill Switch、注入失败还是回滚部分失败，`RunResult.Ledger` 都会
  在返回前写入 `run_finished` 终态事件。

## 最小用法

```go
catalog := chaos.NewMemoryCatalog(/* []chaos.Target */)
engine, err := chaos.NewEngine(catalog, myHook{},
    chaos.WithGuardrails(chaos.GuardrailConfig{
        MaxBlastRadiusPercent: 25,
        MaxAZsPerService:      1,
        ProtectedLabels:       map[string][]string{"tier": {"core"}, "role": nil},
    }),
    chaos.WithProbeInterval(2 * time.Second),
    chaos.WithRollback(chaos.RollbackConfig{
        Timeout: 30 * time.Second, MaxAttempts: 5,
        BackoffBase: 100 * time.Millisecond, BackoffFactor: 2, BackoffMax: 2 * time.Second,
    }),
    chaos.WithLedgerSink(auditJSONL),
)

result, err := engine.Run(ctx, chaos.Plan{
    ID:       "api-latency-001",
    Selector: chaos.Selector{Service: "api", AZs: []string{"az-a"}},
    Actions:  []chaos.Action{{Type: chaos.ActionLatency, Params: map[string]string{"latency_ms": "300"}}},
    Duration: 5 * time.Minute,
    Probes: []chaos.Probe{{
        Name: "api-p99", Interval: 10 * time.Second, FailureThreshold: 3,
        Check: func(ctx context.Context) error { return checkAPIP99(ctx) },
    }},
    KillSwitch: emergencyStopCh,
})
// errors.Is(err, chaos.ErrGuardrail) / chaos.ErrOverlap / chaos.ErrRollback
// result.Status ∈ rejected | completed | aborted | failed
// result.Ledger.Verify() == nil
```

生产接入只需实现 `chaos.Hook`（注入/回滚对接实际故障代理；`Rollback` 必须按
`idempotencyKey` 保证幂等并尊重 `context.Context`），或用 `chaos.HookFunc` 适配函数。

## 测试

```bash
go test -race ./chaos/ -count=1
# 压力/抖动验证
go test -race ./... -count=5 -shuffle=on
```

测试覆盖：爆炸半径边界与拦截、保护标签绝对不可选、单服务跨 AZ 拦截、
并发同集合/同故障域互斥（16 竞争者单赢家）、跨 Engine 共享协调器、
8 路不相交实验并发 `-race`、逆序注入与同键退避重试、稳态连续失败阈值中止、
探针成功重置计数、计划级/引擎级 Kill Switch、永久回滚失败的脏清单与退避次数、
严格回滚时限截断、注入失败的逆序恢复、JSONL 账本导出与哈希链校验。
