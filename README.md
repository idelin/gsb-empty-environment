# dynamicfilter

零外部依赖的 Go 动态过滤协调与裁剪包，语义对齐 Trino/Presto 分布式
HashJoin 的 Dynamic Filtering。

模块路径：

```text
prescreen.local/ps-03e0813784
```

包名：`dynamicfilter`

## 能力

- `Value`：支持 `Int64`、`Float64`、`String` 与独立 `NULL` 标志。
- `Domain`：支持 `NONE`、`ALL`、离散集、有序不相交区间集；提供并集、交集、超限宽化、字节预算回退与成员判断。
- `TupleDomain`：多列合取；Build 分区按列取并集，多个动态过滤器按列取交集。
- `BuildTupleDomain`：把 Build 行转换为过滤域，严格区分普通等值 Join 与 `IS NOT DISTINCT FROM`。
- `Registry` / `DynamicFilterRegistry`：并发安全的多 Build 分区汇聚屏障，支持等待超时放行与晚到生效。
- `SplitStats`：利用 `min`、`max`、`nullCount` 与行数做保守裁剪；缺少统计信息时绝不裁剪。

## 安全不变量

1. **完整收集屏障**：只有收到全部 `ExpectedBuildPartitions` 后，过滤器才进入生效态。此前 `Prune` 永远返回 `false`。
2. **并集合并**：所有 Build 分片按列执行 `Union`，任何分片的键都会被保留。
3. **安全宽化**：离散键超过 `MaxDistinctValues` 时扩为 `[min, max]`；总序列化预算超过 `MaxSizeBytes` 时整列退化为 `ALL`。空 Build 的 `NONE` 不会被字节预算误宽化。
4. **NULL 语义**：普通 `a = b` 丢弃含 `NULL` 的 Build 行并移除 `NULL` 允许位；`NullSafe` 保留 `NULL`。
5. **空 Build 短路**：空 Build（含 `expectedBuildPartitions=0`）产生 `NONE`，即使没有任何 Split 统计信息也可直接裁剪全部 Split。
6. **超时防死锁**：等待超时仅让当前 Scan 无过滤继续，不会永久停用过滤器；晚到的 Build 完整性仍会约束后续 Split。
7. **多过滤器交集**：同一表上的多个完整动态过滤器先求交，再决定是否裁剪；未完成过滤器不参与约束。

## 快速使用

### Build 端

```go
package main

import (
	"fmt"
	"time"

	df "prescreen.local/ps-03e0813784"
)

func main() {
	registry := df.NewDynamicFilterRegistry()

	err := registry.Register(
		"join-customer",
		4, // expectedBuildPartitions
		df.WithKeys("customer_id"),
		df.WithWaitTimeout(2*time.Second),
		df.WithMaxDistinctValues(10_000),
		df.WithMaxSizeBytes(1<<20),
	)
	if err != nil {
		panic(err)
	}

	// 每个 Build 分片独立上报；相同 partitionID 在屏障完成前可幂等替换。
	err = registry.Report(
		"join-customer",
		"build-0",
		df.TupleDomain{"customer_id": df.Discrete(df.KindInt64, df.Int64(7), df.Int64(11))},
	)
	if err != nil {
		panic(err)
	}

	fmt.Println("reported one of four build partitions")
}
```

普通等值 Join 也可直接用 Build 行构造：

```go
rows := [][]df.Value{
	{df.Int64(7)},
	{df.Int64(11)},
	{df.Null()}, // 普通等值 Join 会忽略整行
}
domain, err := df.BuildTupleDomain([]string{"customer_id"}, rows, df.BuildOptions{})
```

`IS NOT DISTINCT FROM` 使用：

```go
domain, err := df.BuildTupleDomain(
	[]string{"customer_id"},
	rows,
	df.BuildOptions{NullSafe: true},
)
```

### Probe 端

```go
scan, err := registry.ScanFilter("join-customer")
if err != nil {
	panic(err)
}

// 超时后返回 pending 快照；此时必须先无过滤扫描。
snapshot := scan.WaitDefault()
if !snapshot.Complete {
	// scan remaining splits without filtering
}

stats := df.SplitStats{Columns: map[string]df.ColumnStats{
	"customer_id": df.NewColumnStats(
		df.Int64(1000), // min
		df.Int64(2000), // max
		0,              // nullCount
		10_000,         // rowCount
	),
}}

decision := scan.Prune(stats)
if decision.Prune {
	// skip the split entirely (zero I/O for this split)
}
```

同一张表同时受多个动态过滤器约束：

```go
decision, err := registry.PruneMany(
	[]string{"join-customer", "join-orders"},
	stats,
)
```

`PruneMany` 会对已完成过滤器求交集；任一过滤器未完成时，仅由已完成过滤器提供约束。

## Domain API 摘要

```go
none := df.None(df.KindInt64)
all := df.All(df.KindInt64)
allNonNull := df.AllNonNull(df.KindInt64)
nullOnly := df.NullOnly(df.KindInt64)

discrete := df.Discrete(df.KindInt64, df.Int64(1), df.Int64(2))
ranges := df.RangeSet(
	df.KindInt64,
	df.RangeBetween(df.Int64(10), df.Int64(20), true, false),
)

merged := discrete.Union(ranges)
clipped := merged.Intersect(df.RangeAtLeast(df.Int64(5), true))
compact := clipped.Compact(1000, 16*1024)

fmt.Println(compact.Contains(df.Int64(10)))
```

区间均为有序、不相交且已规范化的半开/闭区间组合。`NULL` 不存放在值集合或区间中，而由
`Domain.AllowsNull()` 单独表示。

## 测试

```bash
go test ./...
go test -race -count=20 ./...
go vet ./...
```

并发测试覆盖：

- Build 未齐时禁止提前裁剪；
- Build 全量并集后正确裁剪；
- 超限宽化与 `ALL` 回退零漏键；
- 空 Build 的 `NONE` 无统计瞬时短路；
- 等待超时解除阻塞且晚到过滤器继续生效；
- 多过滤器交集裁剪与并发上报/快照/裁剪竞态。
