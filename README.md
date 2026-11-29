# Go OpenTelemetry Native Exponential Histogram

零外部依赖的 OpenTelemetry 原生指数直方图 Go 引擎。固定 `MaxSize`（默认
160）即可覆盖完整 `float64` 动态范围，并通过 `scale` 控制相对精度：

```text
base = 2^(2^-scale)
bucket i = (base^i, base^(i+1)]
```

## 特性

- `scale <= 0` 直接从 IEEE-754 指数与尾数求桶号，正确处理次正规数。
- `scale > 0` 使用对数映射，并对上下边界做双检，防止浮点舍入漂移。
- 精确 2 的幂次落在桶边界时归入前一个桶，符合左开右闭区间。
- 正数、负数、零三区独立计数；`ZeroThreshold` 为闭区间死区。
- 每侧环形桶按需增长；跨度超限时自动多级降阶，严格保持
  `count`、`sum`、`min`、`max` 不变。
- 支持不同 `scale`、`offset`、`ZeroThreshold` 的直方图归约合并。
- 支持 `Quantile`、`Percentile`、`P50`、`P95`、`P99` 对数空间插值。
- 支持 `Snapshot` / `FromSnapshot` 跨进程、跨批次传输。

## 快速使用

```go
package main

import (
	"fmt"

	exponentialhistogram "prescreen.local/ps-a09a115b01"
)

func main() {
	histogram, err := exponentialhistogram.New(
		exponentialhistogram.WithMaxSize(160),
		exponentialhistogram.WithMaxScale(20),
		exponentialhistogram.WithZeroThreshold(1e-9),
	)
	if err != nil {
		panic(err)
	}

	for _, value := range []float64{0.0001, 1, 10, 1000} {
		if err := histogram.Record(value); err != nil {
			panic(err)
		}
	}

	p50, _ := histogram.P50()
	p95, _ := histogram.P95()
	p99, _ := histogram.P99()
	fmt.Println(histogram.Scale(), histogram.Count(), p50, p95, p99)
	fmt.Printf("positive=%+v\n", histogram.PositiveBuckets())
}
```

`Record` 遇到 `NaN` 或 `±Inf` 返回 `ErrNonFinite`，且不会改变任何计数、
桶或统计值。

## 跨批次异阶合并

```go
remote, err := exponentialhistogram.FromSnapshot(
	exponentialhistogram.Snapshot{
		Scale:         3,
		ZeroThreshold: 0,
		Positive: exponentialhistogram.Buckets{
			Offset: -2,
			Counts: []uint64{1, 4, 9},
		},
		Count:     14,
		Sum:       123.4,
		Min:       0.2,
		Max:       8.1,
		HasMinMax: true,
	},
	exponentialhistogram.DefaultConfig(),
)
if err != nil {
	panic(err)
}

if err := histogram.Merge(remote); err != nil {
	panic(err)
}
```

合并时先将输入归约到较低 `scale`，对齐桶偏移，再按合并后的跨度继续降阶
直到两侧均不超过 `MaxSize`。不同零阈值取较大者，完整落入新零区的旧桶
会计入 `ZeroCount`。

## 开发验证

```bash
go test ./...
go vet ./...
```

测试覆盖所有可表示 2 的幂次边界、边界左右相邻浮点值、次正规数、
跨 10 个数量级的多级降阶、正负零混合、全 `float64` 动态范围、快照往返，
以及异阶/异偏移合并后的 P50/P95/P99 精度与计数守恒。
