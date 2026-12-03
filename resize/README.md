# `resize` — In-Place Pod Resize 协调状态机（纯标准库）

导入路径：`prescreen.local/ps-140c8dec65/resize`

该包实现 Kubernetes 1.33+ In-Place Pod Vertical Scaling（`PodResize`）在
**单节点**上的资源协调控制面：并发受理多个 Pod/容器的 CPU/内存
`requests`/`limits` 调整，严格对齐三份视图：

- 期望规格：`PodSpec.Containers[].Resources`（对应 `Spec.Containers[].Resources`）
- 已准入分配额：`PodSnapshot.Allocated`（对应 `Status.AllocatedResources`，
  汇总进 `NodeState.Allocated` 做容量扣除）
- 运行时结果：`ResizeStatus.Phase`（`Proposed -> InProgress -> Deferred /
  Infeasible`，外加内部终态 `Completed` / `RolledBack`）与 `Runtime`
  cgroup/重启适配器的实际写入。

## 状态机

```
            submit(validation)
 (none) ───────────────────────▶ Proposed
                                   │
            ┌──────────────────────┼────────────────────────┐
            │ capacity insufficient│ admission ok           │ immutable/QoS/spec reject
            ▼                      ▼                        ▼
        Deferred ◀── wake ── InProgress ──success──▶ Completed
            │                 │  │
            │ re-eval still   │  └── safety/runtime failure
            │ not fit (requeue)   ▼
            │                RolledBack (compensated)
            └──────────────────────▶ Infeasible (hard)
```

合法转移表见 `fsm.go` 的 `transitionTable`，并由 `CanTransition` 导出测试。

## 核心保证

- **不可变字段拦截**：`PodUID/Namespace/Name/NodeName`、容器名集合、
  `Image` 发生任何漂移都会返回 `*ValidationError`（包裹
  `ErrImmutableField` / `ErrContainerSetDrift`），状态置 `Infeasible`，
  不触碰运行时。
- **QoS 等级冻结**：`QoSOf` 按 K8s 语义推导 `Guaranteed/Burstable/
  BestEffort`；目标规格推导的 QoS 与已运行 Pod 不一致时返回
  `*QoSChangeError`（`ErrQoSClassChanged`）并拒绝。
- **按 ResizePolicy 拆分执行**：
  - `NotRequired` → `Runtime.ApplyResources` 原地热改 cgroup；
  - `RestartContainer` → 所有该策略容器合并为一个协调重启批次
    （`BatchRestarter.RestartContainers`，FakeRuntime 已实现），
    无批量能力时退化为顺序 `RestartContainer`。
  - 执行顺序：先全部内存安全预检 → 热改阶段（规格顺序）→ 重启批次屏障。
- **容量准入与 Deferred 优先级**：节点有效容量 = `Capacity - Reserved`；
  准入投影 = `node.Allocated - 旧 Pod 请求合计 + 新 Pod 请求合计`，
  超出即拦截为 `Deferred`，进入按 `Priority DESC, Seq ASC` 排序的堆队列。
  `RemovePod`、缩容提交后的自动重评估、`NotifyResourcesReleased` /
  `ReevaluateDeferred` 会按优先级顺序唤醒；队首仍不满足则本轮停止
  （严格优先级屏障），等待下一次释放。
- **内存缩容安全预检与原子回退**：每个 `memory.limit` 下调前读取
  `Runtime.MemoryUsage`，要求
  `currentUsage <= floor(newLimit * (1 - Margin))`
  （默认 `Margin=0.10`，可通过 `Config.MemorySafetyMargin` 配置）。
  预检在任何写入前完成；执行期任一动作失败时，按逆序执行补偿
  （热改回旧规格 / 重启回旧规格批次），提交点之前
  `Spec`、`AllocatedResources`、`NodeState.Allocated` 均不修改，
  最终返回 `*RollbackError`（同时 `errors.Is(err, ErrRolledBack)`
  与底层原因），状态为 `RolledBack`。
- **并发安全**：所有公开方法经同一把互斥锁串行化准入与执行（对应
  Kubelet 节点级 resize 单准入通道）；`go test -race` 通过。

## 快速使用

```go
rt := resize.NewFakeRuntime() // 生产环境替换为 cgroup/container runtime 适配器
mgr := resize.NewManager(resize.Config{
    NodeName: "node-a",
    Capacity: resize.Resources{CPUMillis: 100_000, MemoryBytes: 64 << 30},
    Runtime:  rt,
})
mgr.RegisterPod(resize.PodRegistration{Key: podUID, Spec: currentSpec})

result, err := mgr.SubmitResize(ctx, resize.ResizeRequest{
    PodKey:   podUID,
    Priority: 10,
    Proposed: desiredSpec, // 仅 Resources / ResizePolicy 允许变化
})
// result.Phase: Completed | Deferred | Infeasible | RolledBack
```

资源释放后自动唤醒由 `RemovePod` 与成功缩容提交内置触发；外部容量信号可调用
`NotifyResourcesReleased(ctx, reason)`。

## 测试映射

| 可靠性要求 | 测试 |
| --- | --- |
| 超卖拦截 + 延迟唤醒 | `TestOversellInterceptionDefersAndAutoWakes`、`TestDeferredPriorityOrdering`、`TestScaleDownCommitAutoWakesQueue`、`TestNotifyResourcesReleasedReevaluate` |
| 多容器联动重启策略 | `TestMultiContainerCoordinatedRestartPolicy`、`TestCoordinatedRestartBatchFailureRollsBackHotUpdate` |
| 内存缩容安全回退 | `TestMemoryShrinkSafetyRollback`（4 个子测试：超阈值中止、余量内成功、边界、中途失败补偿） |
| 不可变/QoS 守卫 | `TestImmutableAndQoSGuards` |
| 并发与状态机 | `TestConcurrentSubmissionsAreSafe`、`TestFSMTransitionTableAndQoS`、`TestPriorityQueueOrdering` |

运行：

```bash
go test ./...
go test -race -count=1 ./...
```

仅依赖 Go 标准库；`go.mod` 无任何第三方 require。
