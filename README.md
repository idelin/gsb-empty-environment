有状态云原生编排控制器在驱动 StatefulSet 扩缩容与灰度滚动更新时，必须严格遵守有序副本编号（`0..N-1`）、就绪门禁与持久化卷（PVC）保留策略，任何越序删除或 Partition 边界误算都会破坏集群法定人数。请为编排控制面实现可导入的 Go StatefulSet 调谐（Reconcile）状态机包（仅用标准库）。包需支持 `OrderedReady`（严格按序号升序创建且前一序号未 Ready 时阻塞后续创建；缩容按最大序号逆序单步删除；滚动更新按最大序号逆序逐个重建）与 `Parallel` 两种策略；完整实现 `RollingUpdate.Partition` 金丝雀边界（仅更新 `ordinal >= partition` 且允许配合 `maxUnavailable` 并发上限），区分 `OnDelete` 与 `RollingUpdate` 更新模式，以及在 `persistentVolumeClaimRetentionPolicy` 下分别处理缩容（`whenScaled`）与对象删除（`whenDeleted`）的 PVC 保留/回收决策，并在异常坏版本卡住时支持安全回滚。通过多阶段扩缩容、Partition 动态滑动与副本故障注入仿真验证顺序不变量与 PVC 生命周期。

---

## 交付实现

本仓库在**仅使用 Go 标准库**的前提下，交付了可导入的 StatefulSet Reconcile 状态机包、确定性故障注入仿真包、可执行仿真入口与全套测试。

### 目录结构

- `statefulset/`：核心包 `package statefulset`（导入路径 `prescreen.local/ps-187ff48e74/statefulset`）
  - `types.go`：`Spec`、`Status`、`PodView`、`PVCView`、`Store`、`ActionRecord`、`Event` 等领域模型与哨兵错误。
  - `spec.go`：Spec 规范化/校验、`PodName`/`PVCName` 命名、`PartitionValue` 与 `EffectiveMaxUnavailable` 语义（`MaxUnavailable=0` 时 OrderedReady=1 串行、Parallel=无上限）。
  - `reconciler.go`：`Reconciler` 状态机。每次 `Reconcile()` 为一个控制环 tick，依次执行卡住检测 → PVC 回收（`whenScaled`）→ 逆序缩容 → 带门禁创建 → Partition 滚动/回滚调度 → 回滚收敛判定 → 状态汇总，所有变更经 `Store` 下发并写入审计轨迹 `Trace()`。
  - `invariants.go`：可复用不变量校验器（创建就绪门禁 `CheckOrderedCreateGate`、波次内升序 `CheckParallelCreateOrder`、逆序删除 `CheckDescendingDeleteOrder`、Partition 边界 `CheckRevisionBoundary`）。
  - `reconciler_test.go`：基于手写 fake `Store` 的核心单元测试。
- `sim/`：仿真包 `package sim`
  - `cluster.go`：`Cluster` 实现 `statefulset.Store`，提供逻辑时钟、Pod 就绪/终止时延与故障注入（`FaultBadRevision` 坏版本永不 Ready、`FaultCrashLoop` 周期崩溃、`KillPod` 带外删除）。
  - `driver.go`：驱动循环、逐 tick 时间线 `TickRecord`、`WaitReady`/`WaitBoundary`/`WaitStuck` 等待原语与检查报告框架。
  - `scenarios.go`：14 个仿真场景与 `RunAllScenarios()` 套件。
  - `scenario_test.go`：场景测试与 Parallel 突发补充测试。
- `cmd/sts-sim/main.go`：仿真 CLI，逐项打印 139 条不变量检查，任一失败以退出码 1 结束。

### 关键语义

- **OrderedReady**：创建只取最小缺失序号，且 `ordinal-1` 必须存在、未终止且 Ready，否则阻塞；缩容每 tick 只删最大多余序号并等待终止；滚动默认 `maxUnavailable=1`，以 `updateMarkers` 保证“删除高序号 → 重建 → 新 revision Ready → 才删除下一低序号”的严格逆序单步。
- **Parallel**：单趟按序号升序创建全部缺失副本、按序号降序删除全部多余/待更新副本；显式 `MaxUnavailable` 时以“已启动未收敛”标记数为并发窗口上限。
- **Partition**：有效边界 `P`（nil 视为 0；回滚期间临时为 0），仅 `ordinal >= P` 且 revision 不匹配的副本进入滚动候选，候选严格降序调度；Partition 动态滑动（含上滑）不会回滚已更新副本，符合 StatefulSet 语义。
- **OnDelete**：模板变更不产生主动删除；只有副本被带外删除/故障后，重建路径才用当前模板创建新副本。
- **PVC 保留策略**：滚动重建与回滚**永不**删除 PVC；缩容产生的越界 PVC 仅在对应 Pod 完全消失后按 `whenScaled`（Retain/Delete）决策；`DeleteStatefulSet()` 排空全部副本后按 `whenDeleted`（Retain/Delete）决策。Retain 的 PVC 在再扩容同序号时按名称复用，Delete 的 PVC 会被回收并在再扩容时重新供给。
- **安全回滚**：每次模板变更追加单调 `Revision`；`RollbackPrevious`/`RollbackToRevision` 以新修订号承载历史模板（类比 `kubectl rollout undo`）。非强制回滚要求当前 `Status().Stuck`（坏版本副本超过 `StuckAfterTicks` 未 Ready），否则返回 `ErrRollbackUnsafe`；回滚复用同一套逆序就绪门禁重建，并在全部副本恢复目标版本 Ready 后发出 `RollbackCompleted`。

### 作为库使用

```go
import "prescreen.local/ps-187ff48e74/statefulset"

partition := 2
spec := statefulset.Spec{
    Name: "db", Replicas: 3,
    Policy: statefulset.OrderedReady,
    Update: statefulset.UpdateStrategy{
        Mode: statefulset.RollingUpdateMode,
        RollingUpdate: statefulset.RollingUpdateSpec{Partition: &partition, MaxUnavailable: 1},
    },
    Retention: statefulset.PVCRetentionPolicy{WhenScaled: statefulset.RetainPVC, WhenDeleted: statefulset.DeletePVC},
    Template:  statefulset.Template{Image: "db:v2", Version: "v2"},
}

reconciler, err := statefulset.NewReconciler(spec, store) // store 实现 statefulset.Store
if err != nil { panic(err) }

for {
    report, err := reconciler.Reconcile() // 每个控制环 tick 调用一次
    if err != nil { /* 处理 Store 错误并重试 */ }
    _ = report.Status
    // reconciler.Trace() 提供带 Seq/Tick/Reason 的完整动作审计
}

// 运行中动态调整：
_ = reconciler.UpdateSpec(func(s *statefulset.Spec) { s.Replicas = 5 })
reconciler.SetPartition(1)
if reconciler.Status().Stuck {
    _, _ = reconciler.RollbackPrevious(false) // 卡住时安全回滚到上一修订
}
```

生产环境可让 `Store` 的实现对接 Kubernetes API（List/Create/Delete Pod 与 PVC），状态机决策与仿真完全一致。

### 验证命令

```bash
gofmt -l .                 # 无输出表示格式干净
go vet ./...               # 静态检查
go test -count=1 ./...     # 核心单测 + 14 个仿真场景测试
go run ./cmd/sts-sim       # 端到端仿真报告（14 场景 / 139 检查，失败退出码非 0）
```

### 仿真场景覆盖

| 场景 | 验证要点 |
| --- | --- |
| S1 多阶段扩缩容 + Retain | 0→4 升序创建与就绪门禁；4→2 逆序单步删除 `[3,2]`；PVC 保留；2→5 升序创建 `[2,3,4]` 且 PVC-2/3 复用；5→0 删除 `[4..0]` 且 PVC 全保留 |
| S2 扩缩容 + Delete | `whenScaled=Delete` 在 Pod 消失后回收 PVC `[2,1]`；再扩容时 PVC-1/2 重新供给 |
| S3 Partition 动态滑动 | P=3→2→1→0 发布 v2，再以 v3 回滑 P=2→1→0；每阶段边界精确、删除序列 `[3,2,1,0]` 两轮；滚动不回收 PVC |
| S4 严格滚动门禁 | 默认 `maxUnavailable=1`；删除 1 前 2 已 Ready 于 v2、删除 0 前 1 已 Ready；每 tick 至多一个滚动删除 |
| S5/S6 并发上限 | Parallel+MU=2 首波 `[3,2]`、不可用峰值恰好 2；OrderedReady+MU=2 峰值 ≤2 且创建门禁仍成立 |
| S7 Parallel 无上限 | 单 tick 整波删除 `[3,2,1,0]`，峰值不可用=4 |
| S8 OnDelete + KillPod | 模板变更零主动删除；带外 KillPod(2/0) 后仅被删副本以 v2 重建，终态 `{0:v2,1:v1,2:v2}` |
| S9/S10 坏版本回滚 | 坏版本 `v2-bad` 永不 Ready → Stuck 检测；非强制回滚在卡住时放行；S10 证明串行门禁使 P=0 全量发布时仅动 2 号、0/1 保持 v1（法定人数安全）；回滚逆序重建恢复 v1，PVC 全程不动 |
| S11 CrashLoop | 最高序号周期崩溃下滚动删除顺序仍为 `[1,0]`，清故障后收敛 |
| S12/S13 删除 STS | `whenDeleted=Retain` 排空 `[2,1,0]` 后 3 个 PVC 全保留；`whenDeleted=Delete` 随后逆序回收 PVC `[2,1,0]` |
| S14 Partition×maxUnavailable | P=2、N=5、MU=2 组合：仅 `{2,3,4}` 进入金丝雀并按 `[4,3,2]` 逆序波次重建，0/1 永不被删，不可用峰值=2，边界精确 |
