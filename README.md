# PromQL Core Evaluator

零外部依赖的 Go PromQL 核心求值包。它不绑定具体 TSDB，直接对内存中的
`Matrix`/`Vector` 求值，适合嵌入可观测性查询引擎。

包实现了 Prometheus 中最容易被简化实现弄错的语义：

- Staleness Marker 使用精确 IEEE-754 位模式 `0x7ff0000000000002` 识别；瞬时向量
  在 `(t-lookbackDelta, t]` 内选择最新样本，最新样本为 Staleness NaN 时立即剔除，
  不会继续向前回溯。普通 NaN 保留为 NaN。
- 范围向量为 `(t-range, t]`，过滤 Staleness Marker；`rate()` / `increase()` 处理
  多次计数器重置、`1.1 × avgInterval` 外推阈值、零点半间隔修正及计数器零点截断。
  少于两个非陈旧样本时不输出。
- `irate()` 只使用最后两个不同时间戳的样本，处理重置但不外推；`delta()` 使用
  与 `rate()` 相同的外推框架，但不做计数器重置修正。
- 支持 `sum` / `avg` / `min` / `max` / `count` / `topk` 聚合及 `by` / `without`
  分组；`topk` 保留原始标签。
- 支持向量二元运算的 `on` / `ignoring`、`group_left` / `group_right`，并对
  未显式声明的多对多匹配返回错误。

时间戳统一为 Unix 毫秒（`int64`），与 Prometheus 内部时间单位一致。

## 快速开始

```go
package main

import (
	"fmt"
	"time"

	promql "prescreen.local/ps-d199119272"
)

func main() {
	set := promql.Matrix{{
		Labels: promql.Labels{promql.MetricName: "requests_total", "job": "api"},
		Samples: []promql.SamplePoint{
			{T: 10_000, V: 100},
			{T: 20_000, V: 150},
		},
	}}

	engine := promql.NewEngine() // 默认 lookbackDelta = 5m
	instant := engine.InstantVector(set, 20_000)
	fmt.Println(instant[0].V) // 150

	rate := engine.Rate(set, 20_000, 20*time.Second)
	fmt.Println(rate[0].V) // 5
}
```

## 主要 API

- `Engine.InstantVector` / `SelectInstantVector`
- `Engine.RangeVector` / `SelectRangeVector`
- `Rate` / `Increase` / `Delta` / `IRate` / `IDelta` 及对应的 `*Vector` 函数
- `Aggregate` / `EvalAggregation`，配合 `Aggregation{Op: ..., By: ..., Without: ..., K: ...}`
- `VectorBinary`，配合 `VectorMatching{On: ..., Ignoring: ..., GroupLeft: ..., GroupRight: ...}`

详细语义与边界条件见各导出函数的 GoDoc。

## 验证

```bash
go test ./...
```

测试覆盖 Staleness 阻断回溯、开区间边界、计数器多次重置、零点截断与外推阈值、
少于两个样本不输出、`topk` 标签保留、`group_left` / `group_right` 及多对多冲突。
