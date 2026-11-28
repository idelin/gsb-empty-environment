# HPA v2 决策计算包

`prescreen.local/ps-87254c03df/hpa` 是一个零外部依赖、可直接导入的 Go 包，实现了
Kubernetes HorizontalPodAutoscaler `autoscaling/v2` 的核心副本数决策算法：

```
单指标期望副本 -> tolerance 死区 -> 多指标取最大
             -> 扩容/缩容独立稳定窗口 -> 滚动速率策略 -> [minReplicas, maxReplicas]
```

包只依赖 Go 标准库，适用于云原生自动伸缩控制面、仿真器和策略单元测试。

## 快速开始

```go
import (
    "time"

    "prescreen.local/ps-87254c03df/hpa"
)

engine, err := hpa.NewEngine(hpa.Config{
    MinReplicas: 1,
    MaxReplicas: 10,
    Options: hpa.Options{
        Tolerance:               0.1,
        InitialReadinessDelay:   30 * time.Second,
        CPUInitializationPeriod: 5 * time.Minute,
    },
    // nil 表示使用 Kubernetes 默认 behavior。
    Behavior: nil,
})

decision, err := engine.Decide(hpa.Request{
    Now:             time.Now(),
    CurrentReplicas: 4,
    Pods: []hpa.Pod{
        {Name: "api-0", Phase: hpa.PodRunning, Ready: true},
        {Name: "api-1", Phase: hpa.PodRunning, Ready: true},
        // 缺失指标、尚未过了 readiness delay 的新 Pod：
        {Name: "api-2", Phase: hpa.PodRunning, Ready: true,
            StartTime: time.Now().Add(-10 * time.Second)},
        {Name: "api-3", Phase: hpa.PodRunning, Ready: false},
    },
    Metrics: []hpa.Metric{
        {
            Spec:      hpa.ResourceUtilization("cpu", 50),
            PodValues: map[string]float64{"api-0": 120, "api-1": 120},
            Requests:  map[string]float64{"api-0": 100, "api-1": 100},
        },
        {
            Spec:      hpa.PodsAverageValue("http_requests_per_second", 100),
            PodValues: map[string]float64{"api-0": 90, "api-1": 110},
        },
    },
})
// decision.MetricDesiredReplicas 是取 max 后的原始推荐值；
// decision.StabilizedReplicas  是稳定窗口处理后的值；
// decision.DesiredReplicas     是速率策略与边界钳制后的最终值。
```

只需要单步计算而不需要历史状态时，可直接使用：

```go
rec, err := hpa.CalculateMetric(currentReplicas, pods, metric, now, hpa.DefaultOptions())
result, err := hpa.EstimateMetrics(currentReplicas, pods, metrics, now, hpa.DefaultOptions())
```

## 指标公式

符号：

- `I`：参与均值的 Pod，要求 Ready、有观测、非 CPU 冷启动。
- `M`：Unready、缺失指标或 CPU 冷启动的 Pod（不含被完全忽略的 Pod）。
- `N = I + M`。
- `U`：已参与均值的 usage/value 之和；`R`：已参与均值的 request 之和。
- `ratio = 观测值 / 目标值`；`target` 为绝对目标或 `targetUtilization/100`。

| 指标类型 | 观测值 | ratio | 期望副本数 |
| --- | --- | --- | --- |
| `Resource` + `Utilization` | `U_I / R_I` | `observed / (target%/100)` | 扩容 `ceil(ratio * N)`，其中缺失 Pod 按 0% 参与 |
| `Resource` + `AverageValue` | `U_I / I` | `observed / targetAverageValue` | 扩容 `ceil(U_I / target)`；缩容 `ceil((U_I + M*target) / target)` |
| `Pods` + `AverageValue` | `U_I / I` | `observed / targetAverageValue` | 同上 |
| `Object`/`External` + `Value` | `value` | `value / targetValue` | `ceil(ratio * currentReplicas)` |
| `Object`/`External` + `AverageValue` | `value / currentReplicas` | `observed / targetAverageValue` | `ceil(value / targetAverageValue)` |

方向只由可用 Pod 的 `ratio` 决定。单指标结果不会逆着自己的方向移动：
扩容推荐下限为当前副本数，缩容推荐上限为当前副本数。

缩容分支的乘数是 Pod 列表中仍然存在的副本数（`I + M + young`，其中 `young` 是仍在
`initialReadinessDelay` 内的 Pod），不是 `N = I + M`，也不是未经筛选的
`currentReplicas`：被指标计算排除的年轻 Pod 仍然作为现有副本参与下限保护，避免
因为“暂时没有观测”而把它们错误缩掉；标记删除/已完成的 Pod 则不计入。

## 缺失指标的非对称保守处理

| Pod 状态 | 扩容方向 | 缩容方向 |
| --- | --- | --- |
| Ready 且有观测 | 正常参与均值 | 正常参与均值 |
| Unready | 按 0% 利用率计入（只占 request，不产生 usage） | 按 100% 利用率计入（usage = request） |
| 缺失指标 | 按 0% 利用率计入 | 按 100% 利用率计入 |
| CPU 冷启动（`cpuInitializationPeriod` 内） | 忽略其观测，按 0% 计入 | 忽略其观测，按 100% 计入 |
| 平均类指标（Pods/Resource AverageValue）缺失 Pod | 按 0 计入 | 按 `targetAverageValue` 计入 |

不计入指标均值与 `M` 的 Pod：

- `DeletionTimestamp != nil` 或 `MarkedForDeletion == true`：完全忽略，也不进入缩容基数；
- `Succeeded` / `Failed`：完全忽略，也不进入缩容基数；
- 缺失指标且启动时间仍在 `initialReadinessDelay` 内：不计入均值，但仍计入缩容基数。

`Resource`/`Utilization` 的缺失 Pod 在缩容时使用该 Pod 自己的 request；request
未知时回退为已参与 Pod 的平均 request。

## tolerance 死区

当 `|ratio - 1| <= tolerance` 时，该指标直接推荐当前副本数。默认
`tolerance = 0.1`（可通过 `Options.Tolerance` 覆盖）。`Options.Tolerance == 0`
表示使用默认值；负值表示关闭死区。多指标结果取所有单指标推荐值的最大值。

## 稳定窗口

扩容与缩容各自维护一份推荐值历史，按事件时间戳清理过期样本：

- `scaleUp.stabilizationWindowSeconds > 0`：取窗口内推荐值的 **最小值**；
- `scaleDown.stabilizationWindowSeconds > 0`：取窗口内推荐值的 **最大值**；
- 窗口为 `0`：直接使用当前推荐值，并清空对应历史。

历史只在对应方向（`metricDesired > current` 或 `< current`）写入，两份历史互不影响。

## 滚动速率策略

事件台账记录真实发生的扩缩容（`ScaleEvent{Time, FromReplicas, ToReplicas}`）。
`Engine` 在 `Decide` 真正改变副本数时自动追加事件；外部变更可通过
`RecordEvent` 写入，进程重启时可通过 `Config.InitialEvents` 预置。

对于每个策略 `(Type, Value, periodSeconds)`：

```text
扩容：consumed = Σ max(delta, 0)        （delta > 0 且事件时间在 [now-period, now]）
      periodStart = currentReplicas - consumed
      Pods    -> periodStart + Value
      Percent -> ceil(periodStart * (1 + Value/100))

缩容：consumed = Σ max(-delta, 0)       （delta < 0 且事件时间在 [now-period, now]）
      periodStart = currentReplicas + consumed
      Pods    -> periodStart - Value
      Percent -> floor(periodStart * (1 - Value/100))
```

每条策略得到的是“本周期最多允许到达的副本数”。然后按 `selectPolicy` 融合：

- `Max`：允许最大变化量。扩容取最大 proposed，缩容取最小 proposed。
- `Min`：允许最小变化量。扩容取最小 proposed，缩容取最大 proposed。
- `Disabled`：该方向禁止扩缩容。

最后结果钳制到 `[minReplicas, maxReplicas]`。如果配额已耗尽，扩/缩容方向保持
当前副本数，不会经由反向通道“反弹”。

`Config.Behavior == nil` 时使用 Kubernetes 默认值：

```text
scaleUp:   stabilizationWindowSeconds=0,   selectPolicy=Max,
           policies=[Pods 4/15s, Percent 100%/15s]
scaleDown: stabilizationWindowSeconds=300, selectPolicy=Max,
           policies=[Percent 100%/15s]
```

传入非 nil 的零值 `&Behavior{}` 可关闭稳定窗口和速率策略。

## minReplicas = 0

- 缩容 `Percent 100%` 可从 1 个副本降到 0；
- 扩容 `Percent` 策略从 0 起步时至少允许前进 1 个副本，避免永久卡在 0；
- 最终结果始终满足 `0 <= minReplicas <= desiredReplicas <= maxReplicas`。

## 主要 API

| API | 作用 |
| --- | --- |
| `CalculateMetric` | 计算单个指标的期望副本数 |
| `EstimateMetrics` | 计算多个指标并取最大 |
| `NewEngine` / `(*Engine).Decide` | 带历史与事件台账的完整决策周期 |
| `ScaleUpLimit` / `ScaleDownLimit` | 单独应用某个方向的滚动策略 |
| `ReplicasAddedInPeriod` / `ReplicasDeletedInPeriod` | 查询滚动窗口内已消耗配额 |
| `RecordEvent` / `Events` | 维护、观察扩缩容事件台账 |

## 测试

```bash
go test ./...
go test -race ./...
```

测试覆盖：

- 四类指标公式与多指标取最大；
- 扩容/缩容方向下缺失指标的非对称补齐；
- `cpuInitializationPeriod` 冷启动毛刺与 `initialReadinessDelay`；
- `tolerance` 边界（含 0.9、1.05、自定义 0.2、关闭死区）；
- 缩容稳定窗口取最大值、扩容稳定窗口取最小值；
- `Pods` 与 `Percent` 双策略在 `selectPolicy=Min/Max/Disabled` 下的滚动配额扣减；
- `periodStart` 基准副本数、`[now-period, now]` 边界；
- `minReplicas=0` 缩到 0、从 0 扩容以及 `[min, max]` 钳制。

## 说明

- `Engine` 不是并发安全的；控制循环中请串行调用 `Decide`/`RecordEvent`。
- 某个指标完全没有可用观测时，该指标推荐当前副本数（不制造扩缩容方向），避免
  因数据缺失导致误动作。
- `Object`/`External` 指标没有逐 Pod 观测，因此非对称缺失补齐只作用于
  `Resource`/`Pods`；它们使用当前副本数作为基准。
- `Options` 中的两个 duration 为 `0` 时关闭对应检查；`DefaultOptions()` 和
  `DefaultConfig()` 会填入 Kubernetes 的 5m/30s 默认值。
