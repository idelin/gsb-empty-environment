# `indexsplit` 使用说明

模块路径为 `prescreen.local/ps-2ade7621ea`，根包即 `indexsplit`，可直接导入：

```go
import "prescreen.local/ps-2ade7621ea"
```

## 语义约定

- 谓词使用 SQL 三值逻辑：比较遇到 `NULL` 得 `UNKNOWN`；`AND/OR/NOT` 按三值表计算。
- 部分唯一索引只包含谓词求值为 `TRUE` 的行；`FALSE` 和 `UNKNOWN` 都不进索引。
- `NullsDistinct` 下，任一索引键分量为 `NULL` 的条目不参与唯一冲突；`NullsNotDistinct` 下 `NULL` 分量按相等处理。
- 每个事务先按输入顺序应用全部行更新，再在事务结尾检查延迟唯一约束。冲突或执行失败时丢弃该事务的全部暂定表状态和索引条目。
- 同一事务内的 `Update` 切片顺序保持不变；跨事务求解只增加或删除原始批次方向上的顺序约束。

## 构造输入

```go
cfg := indexsplit.IndexConfig{
    Name:       "ux_partial",
    KeyColumns: []string{"k"},
    Predicate:  indexsplit.Eq(indexsplit.Col("flag"), indexsplit.IntValue(1)),
    NullPolicy: indexsplit.NullsNotDistinct,
}

batch := &indexsplit.Batch{
    Name:  "batch-1",
    Index: cfg,
    Transactions: []indexsplit.Transaction{
        {ID: "t0", Updates: []indexsplit.Update{
            indexsplit.NewRowUpdate("row-a", map[string]indexsplit.Value{
                "flag": indexsplit.IntValue(1),
            }),
        }},
    },
}

candidates := []indexsplit.CandidateTable{
    {Name: "initial-a", Rows: tableA},
    {Name: "initial-b", Rows: tableB},
}

reference, err := indexsplit.NewReference(batch, candidates)
```

`NewReference` 会按原始顺序对每个候选初始表执行一次完整批次，并保存每个事务的提交/冲突结果、索引变化和最终快照。

## 求解最优偏序

```go
// 任意原始方向前向边中的最少边集；所有拓扑扩展都必须等价。
minimal, err := indexsplit.SolveMinimalOrder(reference)

// 严格只保留/删除原始相邻事务链边 i -> i+1。
chain, err := indexsplit.SolveChainOrder(reference)

// 选择两个工作器的事务分配；每个工作器保持其分配事务的原序，
// 只把不同工作器之间的显式同步边计入 CrossEdgeCount。
workerPlan, err := indexsplit.SolveTwoWorker(reference)
```

三个求解器都是精确的：反例引导搜索遇到一个坏拓扑序时，任何有效边集都必须包含至少一条能排除该反例的边；迭代加深保证返回边数最少。`SolveTwoWorker` 还穷举所有非空二分配，并先验证零跨边分配，再验证单边跨同步方案；连续分配加一条边界边始终能恢复原链，因此自由分配下最优跨边数只能是 0 或 1。

## 校验候选与最短分歧

```go
report, err := indexsplit.VerifyOrder(reference, candidateOrder)
if !report.Valid {
    d := report.Divergence
    // d.Prefix: 最短分歧拓扑前缀
    // d.Table:  触发分歧的候选初始表
    // d.Expected/d.Actual: 两侧事务结果
    // d.PrefixIndexDiff / d.FinalIndexDiff: 两侧索引增删
    // d.ReferenceTrace / d.CandidateTrace: 逐事务索引变化
}

divergence := indexsplit.FindShortestDivergence(reference, candidateOrder)
badOrders, total, err := indexsplit.ExhaustiveCheck(reference)
```

`FindShortestDivergence` 按前缀长度递增搜索：事务结果不一致在该事务执行点立即报告；结果全同但最终索引不同时，在完整排列处报告。

## 已验证场景

运行：

```bash
go test ./...
go test -race ./...
```

测试覆盖：

- 三笔事务分别贡献谓词激活、键移动、谓词激活，任意两两组合均无冲突，但三笔按特定顺序执行时才出现重复索引键。
- 同一事务内先把 `A` 的键改成 `2`、再把 `B` 的键改成 `1`；延迟约束在事务结尾判定交换后无冲突并提交。
- 谓词 `flag = 1` 对 `NULL` 行返回 `UNKNOWN`，该行不进入部分唯一索引，也不会与同键 `TRUE` 行冲突。
- 四个候选初始表下的求解与校验。
- 事务结果相同但最终索引因覆盖顺序不同而分歧时的最短前缀和索引差异。
- `NULLS DISTINCT` 与 `NULLS NOT DISTINCT` 对同一事务内多个 NULL 键更新的不同提交和回滚行为。
