云原生事件驱动自动扩缩框架（KEDA ScaledObject / ScaledJob 架构）需要根据来自消息队列积压深度、时序指标均值等多路外部 Scaler 的混合激活信号与真实数值，在 `[0, minReplicaCount..maxReplicaCount]` 之间平稳完成从零冷启动激活（Zero-to-One Activation）、受冷却窗口（CooldownPeriod）与稳定期保护的平滑缩容、以及应对单次指标采样缺失的回退容错。请为事件驱动调度面实现可导入的 Go 弹性触发裁决与缩放状态机包（仅用标准库）。包需实现：多路异构 Scaler 指标聚合（严格区分决定是否允许归零的布尔 `IsActive` 激活相位与按 `targetValue` 向上取整的期望副本数计算，支持 `Active`、`Inactive` 与 `Error` 回退策略 `ignore`/`max`）、处理从 0 副本激活至 `idleReplicaCount`/`minReplicaCount` 期间对 `PollingInterval` 与 `CooldownPeriod` 的防抖抑制（只有全部 Scaler 连续处于 `Inactive` 状态且越过冷却截止点才允许缩回 0）、支持 `Scale-to-Zero` 缩容速率限制与单轮缩容步幅钳位，以及针对 `ScaledJob` 的批处理并行配额算术（扣除集群正在运行的 `Running` 作业数避免重复过量起跑）。通过多 Scaler 半失效、冷却窗边界防震荡与批处理并发扣除测试验证稳定性。

---

## 实现：`scaling` 包（仅标准库）

导入路径：`prescreen.local/ps-233042baa9/scaling`，包名 `scaling`。

**文件结构**
- `scaling/config.go`：`Config`（`MinReplicaCount`/`MaxReplicaCount`/`IdleReplicaCount`/`PollingInterval`/`CooldownPeriod`/`MaxScaleDownStep`/`ScaleDownRate`/`Fallback`）、`FallbackPolicy`（`ignore`/`max`）、配置校验与激活/保护基线。
- `scaling/metric.go`：`Sample{IsActive, Value, TargetValue}`、`Result{Sample, Err}`、`Aggregate` 多路聚合、`CeilRatio`（`ceil(value/target)`）、`Status`/`Phase` 三态相位。
- `scaling/machine.go`：`Machine` 缩放状态机、`Reconcile(ReconcileInput)` 与 `Decision`（`Action`：`Activate`/`ScaleUp`/`ScaleDown`/`Hold`，冷却截止点、归零许可、本轮步幅等可观测字段）。
- `scaling/governor.go`：单轮缩容步幅钳位 + 向零速率令牌桶。
- `scaling/pollgate.go`：按 `PollingInterval` 的轮询节拍去抖门。
- `scaling/scaler.go` / `scaling/engine.go`：`Scaler` 接口、`PollAll` 并发采集（单路 error/panic 隔离）、`Engine` 编排（采集→裁决→`Applier` 下发）。
- `scaling/job.go`：`PlanScaledJobs` 的 ScaledJob 并行配额算术（扣除 `Running`+`Pending`，钳到 `MaxJobs` 剩余槽位）。

**裁决契约**
- 激活通道与数值通道分离：任一被采纳 Scaler `IsActive=true`（或 `max` 回退的错误路）→ 整体 `Active`；`DesiredRaw` 取各路 `ceil(Value/TargetValue)` 最大值，`Inactive` 不抹掉残余数值。
- Error 回退：`ignore` 丢弃故障路（全部不可用则 `Unknown` 并 Hold）；`max` 视同 Active 且期望副本兜底为 `MaxReplicaCount`。
- Zero-to-One：`CurrentReplicas=0` 且 `Active` 时目标至少为 `ActivationFloor`（`IdleReplicaCount` 优先，否则 `MinReplicaCount`，且 ≥1）。
- 归零门：仅当整体 `Inactive`、连续 Inactive 段未被任何 Active 重置、且 `now >= InactiveSince+CooldownPeriod`（边界含等号）时才允许目标为 0；冷却窗内缩到 `ProtectedFloor`（Idle/Min）或保持当前。
- 缩容治理：每轮减量先受 `MaxScaleDownStep` 钳位，再受 `ScaleDownRate` 令牌桶约束；扩容不受限。
- ScaledJob：`StartCount = min(max(0, clamp(ceil(depth/target),Min,Max)-Running-Pending), max(0,Max-Running-Pending))`。

**验证**

```bash
go build ./...
go vet ./...
gofmt -l scaling/
go test ./... -count=1 -v
go test -race ./... -count=1
```

测试覆盖三大稳定性场景：`TestMultiScalerHalfFailure`（三路半失效 + ignore/max 双策略）、`TestCooldownBoundaryAntiFlap`（截止前 1ns 抑制、截止时刻放行、Active 抖动重置冷却、Idle 保护基线）、`TestScaledJobRunningDeduction`（Running/Pending 扣除与槽位钳位），另含步幅钳位、速率令牌桶、轮询节拍门、并发采集 panic 隔离、引擎端到端与配置校验。
