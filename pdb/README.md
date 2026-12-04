# pdb

可嵌入集群控制面的 PodDisruptionBudget 预算计算与并发 Eviction 裁决包，仅依赖
Go 标准库。

## 预算计算

`desiredHealthy(spec, expectedPods)` 严格遵循上游 disruption controller：

- `minAvailable`
  - 整数 `N`：期望健康数为 `N`
  - 百分比 `P%`：`ceil(P/100 * expectedPods)`，向上取整
- `maxUnavailable`
  - 整数 `N`：`expectedPods - N`
  - 百分比 `P%`：`expectedPods - ceil(P/100 * expectedPods)`
- 百分比用整数运算 `(total*pct + 99) / 100` 实现，杜绝浮点误差；`0%`/`100%`
  边界按规范严密处理，结果钳制在 `[0, expectedPods]`
- 两者均未设置时应用上游默认 `maxUnavailable: 1%`；同时设置视为非法 spec
- `expectedPods` 取「实际匹配 Pod 数」与「所属控制器（Deployment/StatefulSet
  等）`spec.replicas`」的较大值，缩放尚未就绪时仍按控制器期望规模保护预算

实时状态按公式重算：

```
currentHealthy     = Ready 且非终态、非删除中的匹配 Pod 数
disruptionsAllowed = max(0, currentHealthy - desiredHealthy)
```

## 在途驱逐追踪

`disruptedPods` 登记已批准但 Pod 对象尚未从 API 删除的驱逐记录：

- 同一 Pod 的重复 Eviction 幂等放行，不重复扣减
- Pod 被硬删除（`DeletePod`/`MarkPodDeleted`）、进入终止态/删除中，立即释放槽位
- 记录超过 `MaxDisruptedPodAge`（2 分钟，可用 `WithDisruptedTTL` 覆盖）自动
  过期，防止驱逐丢失导致预算死锁

## unhealthyPodEvictionPolicy

- `IfHealthyBudget`（默认）：Running 但未 Ready 的不健康 Pod 仍占用预算槽位，
  只有预算有余量时才能驱逐
- `AlwaysAllow`：Running 且未 Ready 的 Pod 即使 `disruptionsAllowed == 0` 也
  始终放行且不扣预算，保证节点排空不卡死；Pending 等非 Running 的未就绪 Pod
  不享受豁免

## 多 PDB 与并发裁决

- 一个 Pod 同时被多个 PDB 选中时直接返回 `ErrMultiplePDBs`（Kubernetes 禁止
  PDB 选择器重叠）
- 所有裁决在单个互斥锁下原子完成：检查余量 → 登记 `disruptedPods` 一次完成，
  并发风暴下绝不超额放行
- `EvictionRequest.PodResourceVersion` 提供乐观并发前置条件，版本不匹配返回
  `ErrConflict`
- 无任何 PDB 匹配的 Pod 直接放行；未调度到节点的 Pod 返回 `ErrPodNotScheduled`

## 快速上手

```go
mgr := pdb.NewManager(
    pdb.WithScaleResolver(resolver), // 可选：控制器规模来源
)
minAvailable := pdb.FromString("50%")
_ = mgr.UpsertPDB(pdb.PodDisruptionBudgetSpec{
    Name:         "web-pdb",
    Namespace:    "default",
    Selector:     pdb.LabelSelector{MatchLabels: map[string]string{"app": "web"}},
    MinAvailable: &minAvailable,
})
mgr.UpsertPod(&pdb.Pod{UID: "p1", Name: "web-1", Namespace: "default",
    NodeName: "node-1", Phase: pdb.PodRunning, Ready: true,
    Labels: map[string]string{"app": "web"}})

decision, err := mgr.Adjudicate(&pdb.EvictionRequest{PodName: "web-1", Namespace: "default"})
status, _  := mgr.Status("default", "web-pdb")
```

## 测试

```sh
go test -race ./...
go test -cover ./...
```

覆盖百分比取整边界（`0%`/`100%`/非整除向上取整）、`IfHealthyBudget` 与
`AlwaysAllow` 对照、多 PDB 重叠拒绝、2 分钟过期清理、乐观版本冲突以及 50
并发驱逐请求下严格不破预算底线。
