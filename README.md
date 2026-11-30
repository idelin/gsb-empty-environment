零外部依赖的 Go 包，实现 Kubernetes HPA `autoscaling/v2` 的核心调谐语义：Pod 指标分类与保守回退、`tolerance` 死区、双向稳定窗口、多策略叠加限速，以及 `[minReplicas, maxReplicas]` 严格裁剪。

模块路径：`prescreen.local/ps-6fb6454ed8`，导入包名：`hpa`。

## 快速使用

```go
import (
    "time"

    hpa "prescreen.local/ps-6fb6454ed8"
)

autoscaler, err := hpa.NewAutoscaler(hpa.AutoscalerConfig{
    MinReplicas: 1,
    MaxReplicas: 20,
    Tolerance:   0.1,
    CPUInitializationPeriod: 5 * time.Minute,
    ScaleUpStabilizationWindow:   0,
    ScaleDownStabilizationWindow: 300 * time.Second,
    ScaleUpRules: hpa.ScalingRules{
        Policies: []hpa.ScalingPolicy{
            {Type: hpa.PodsPolicy, Value: 4, PeriodSeconds: 60},
            {Type: hpa.PercentPolicy, Value: 100, PeriodSeconds: 60},
        },
        SelectPolicy: hpa.MaxPolicy,
    },
    ScaleDownRules: hpa.ScalingRules{
        Policies: []hpa.ScalingPolicy{
            {Type: hpa.PercentPolicy, Value: 20, PeriodSeconds: 60},
            {Type: hpa.PodsPolicy, Value: 2, PeriodSeconds: 60},
        },
        SelectPolicy: hpa.MaxPolicy,
    },
})

decision, err := autoscaler.Reconcile(now, currentReplicas, []hpa.MetricObservation{
    {
        Name: "cpu", Type: hpa.ResourceMetric, TargetValue: 100,
        Pods: []hpa.PodMetric{
            {Name: "a", Ready: true, HasMetric: true, Usage: 80},
            {Name: "b", Ready: true, HasMetric: false},
        },
    },
    {
        Name: "queue", Type: hpa.ExternalMetric,
        CurrentValue: 250, TargetValue: 100,
    },
})

if decision.FinalReplicas != currentReplicas {
    // Apply the scale first, then record the exact event for future rate
    // calculations. ReconcileAndRecord is available for simulations.
    autoscaler.RecordScale(now, currentReplicas, decision.FinalReplicas)
}
```

## 语义与顺序

每个调谐周期按以下顺序执行：

1. 对每个指标独立计算建议副本数；任意指标无可用数据时，该指标形成保守的当前副本数下限。多指标最后取最大值。
2. 将原始建议写入稳定窗口历史，按方向应用稳定窗口。
3. 对稳定后的目标应用对应方向的速率策略。
4. 严格裁剪到 `[minReplicas, maxReplicas]`。`minReplicas == 0` 支持缩零；目标为 0 且指标显示正向需求时，安全唤醒到 1。

Pod 分类：

- `Ready`：就绪且有指标。
- `Unready`：未就绪但有指标，仅可进入扩容保守路径。
- `Missing`：没有指标。扩容时按 0% 消费计入；缩容时按 100% 目标消费计入。
- `Ignored`：显式忽略，或处于 `cpuInitializationPeriod` 内的未就绪 Pod。

缺失指标按初始比率判断扩缩方向，随后注入保守值并重算；若注入导致扩缩方向翻转，保持当前副本数。`Missing` 全部无数据时不做缩容。容差使用闭区间 `|ratio - 1| <= tolerance`。

稳定窗口记录的是裁剪前的原始推荐值。缩容取窗口内最大推荐值，扩容取窗口内最小推荐值；结果不会反向跨越当前副本数。默认扩容窗口 0s、缩容窗口 300s；`DisableScaleDownStabilization` 可显式关闭缩容窗口。

速率策略的时间线由精确的 `from -> to` 变更事件组成。`Percent` 以窗口起始时刻的副本数为基准向上取整，窗口内已经发生的同方向变更会先扣除。`Max` 选择允许变化最大的策略，`Min` 选择最小的策略，`Disabled` 关闭该方向。

## 测试

```sh
go test ./...
go test -race ./...
```

测试覆盖 Missing/Unready 的不对称规则、容差边界、双向稳定窗口、300s 缩容防抖、`Pods` + `Percent` 叠加、SelectPolicy、窗口起始基准、过期事件、零副本与 min/max 裁剪。
