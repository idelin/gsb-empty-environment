# Cascades Go 代价优化器核

零外部依赖、可直接导入的 Go Cascades 查询优化器。实现逻辑等价类 Memo、
Group Merge、探索/实现规则、物理属性 `(OrderSpec, DistSpec)` 求解、
`Sort`/`Exchange` Enforcer 比较以及带 `costUpperBound` 的精确
Branch-and-Bound 自顶向下搜索。

模块路径：

```text
prescreen.local/ps-a874b27980
```

包名：`cascades`。

## 快速开始

```go
package main

import (
	"fmt"

	cascades "prescreen.local/ps-a874b27980"
)

func main() {
	a := cascades.NewTable("A", 10_000, map[string]cascades.ColumnStats{
		"id":  {Distinct: 10_000, Min: 1, Max: 10_000},
		"grp": {Distinct: 100, Min: 1, Max: 100},
	})
	a.Indexes = []cascades.Index{
		cascades.NewIndex("a_id", cascades.Col("A", "id")),
		cascades.NewIndex("a_grp", cascades.Col("A", "grp")),
	}
	b := cascades.NewTable("B", 10_000, map[string]cascades.ColumnStats{
		"aid": {Distinct: 10_000, Min: 1, Max: 10_000},
	})
	b.Indexes = []cascades.Index{
		cascades.NewIndex("b_aid", cascades.Col("B", "aid")),
	}

	query := cascades.InnerJoin(
		cascades.Scan("A"),
		cascades.Scan("B"),
		cascades.Eq(cascades.Col("A", "id"), cascades.Col("B", "aid")),
	)

	opt := cascades.NewOptimizer(cascades.NewCatalog(a, b))
	plan, err := opt.Optimize(
		query,
		cascades.RequireOrder(cascades.Asc(cascades.Col("A", "id"))),
		cascades.NoCostBound,
	)
	if err != nil {
		panic(err)
	}
	fmt.Println(plan)
}
```

## 逻辑与物理算子

- 逻辑：`Scan`、`Filter`、`Project`、`InnerJoin`、`Aggregate`
- 物理：`SeqScan`、`IndexScan`、`HashJoin`、`MergeJoin`、`Sort`、
  `HashAgg`、`StreamAgg`、`Exchange`，以及必要的 `PhysFilter` /
  `PhysProject`
- 统计：表行数、列 NDV/Min/Max/NullFraction、过滤选择率、
  Join 等值选择率、聚合分组基数
- 索引：`Index{Name, Columns, Descending}`；`IndexScan` 直接声明索引顺序

`IndexScan` 的顺序会参与属性满足判断，因此 `MergeJoin`、`StreamAgg`
可以直接使用索引顺序；无法直接满足时，优化器会比较
“强制子计划产出属性”和“无约束最优计划 + 顶部 Enforcer”的总代价。

## Memo 与 Group Merge

`Memo.Insert` 递归插入逻辑树，复用结构相同的子树。每个
`GroupExpression` 有稳定指纹：

```go
fingerprint := expr.Fingerprint()
sameGroup := memo.Insert(query) == memo.Insert(query)
```

`Memo.MergeGroups(a, b)` 使用 union-find 合并等价类，并保证：

1. 所有引用被合并 Group 的父表达式都会被重写到存活 Group；
2. 重写后的表达式重新去重；
3. 去重产生的跨 Group 结构重复会继续触发传递合并；
4. 合并后物理计划缓存和统计缓存失效，但已触发的
   `(GroupExpression, Rule)` 记录保留，规则不会重复运行。

可用 `memo.Validate()` 检查悬挂引用、直接自环和组内重复表达式。

## 探索规则

内置规则：

- `filter-into-join`
- `filter-into-project`
- `filter-merge`
- `filter-into-aggregate`
- `join-commutativity`
- `join-associativity-left`
- `join-associativity-right`
- `join-bushy-repartition`
- `project-merge`
- `project-into-join`

同一规则在同一 `GroupExpression` 上只执行一次。四表内连接会枚举
`A|BCD`、`AB|CD`、`AC|BD` 等全部顶层分割形式。

## 属性与上界

```go
required := cascades.Require(
	cascades.OrderSpec{
		cascades.Asc(cascades.Col("A", "grp")),
	},
	cascades.DistHashOn(cascades.Col("A", "id")),
)

plan, err := cascades.NewOptimizer(catalog).Optimize(
	query,
	required,
	120_000, // 总代价上界
)
if errors.Is(err, cascades.ErrCostUpperBound) {
	// 当前上界内不存在可用计划
}
```

- 正数上界启用 Branch-and-Bound；非正数或 `NaN` 等价于无上界。
- 上界内的结果与 `OptimizeNoPrune` 的结果一致。
- 无可行属性计划返回 `ErrNoPlan`。
- 属性可行但上界不足时返回 `ErrCostUpperBound`。

## 验证

```bash
go test ./...
go vet ./...
```

测试覆盖：

- 四表 Join 交换律/结合律/浓密树枚举终止且不重复触发规则
- Group Merge 重写父表达式并传递去重
- 索引顺序免除 `Sort`，选择 `MergeJoin` / `StreamAgg`
- 上界剪枝与无剪枝穷举计划、代价完全一致
- 谓词下推后基数变化驱动 `MergeJoin` -> `HashJoin` 计划翻转
- `Sort` / `Exchange` Enforcer 与组合属性
