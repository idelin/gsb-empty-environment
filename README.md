# pairprescreen

`pairprescreen` 是供数据库扫描器导入的 Go 包。它根据两列字典频数、联合频数区间和 WHERE 谓词，计算所有可行行配对中选中行数的精确最小值、最大值，并返回分别达到两个端点的稀疏联合频数表。

## 建模

- 每个字典值是一个二分运输网络节点，不创建逐行数组。
- 每个值对是一条左节点到右节点的边，容量为联合频数上界，并先扣除固定下界。
- 源边和汇边容量是字典边际减去相关联合下界后的剩余供需量。
- 可行性由整容量最大流判断；端点由 0/1 费用最小费用流判断。
- 所有容量、边际和求和都使用 `math/big`，支持页行数为 `math.MaxUint64`。
- 未列出的值对默认区间是 `[0, Rows]`；同一值对的多条限制取交集。
- SQL 三值逻辑由包内独立求值器处理，比较遇到 `NULL` 得到 `UNKNOWN`，只有 `TRUE` 会计数。

不可行时返回 `*pairprescreen.Infeasibility`。残量供需冲突会携带 `CutProof`，调用方可独立重算：

`sum(源侧左节点剩余供应) + sum(源侧左节点到汇侧右节点的剩余单元上界) < 剩余总流`

## 扫描器示例

可运行示例位于 `cmd/scanner-example`：

```bash
go run ./cmd/scanner-example
```

典型调用：

```go
result, err := pairprescreen.Solve(header, predicate)
if err != nil {
    var infeasible *pairprescreen.Infeasibility
    if errors.As(err, &infeasible) {
        if checkErr := witness.CheckInfeasible(header, predicate, err); checkErr != nil {
            return checkErr
        }
    }
    return err
}
if err := witness.CheckFeasible(header, predicate, result); err != nil {
    return err
}
```

`pairprescreen/witness` 不依赖求解器内部网络表示，会重新检查边际、交集后的联合区间、稀疏表总量、谓词选中数以及割证明。

## 谓词

支持的谓词节点：

- `And`、`Or`、`Not`
- `Equal`、`LessThan`
- `IsNull`

操作数可以是 `ColumnRef{Index: 0}`、`ColumnRef{Index: 1}` 或 `Constant`。`NullInt64{Valid: false}` 表示 SQL `NULL`。

## 验证

```bash
go test ./...
go vet ./...
```

测试包含：

- 小页枚举所有实际可行联合矩阵，核对最小、最大端点和返回的稀疏表。
- 相同边际下，联合下界强制提高过滤选中数。
- 局部区间合法但只有全局供需冲突，并由割证明验证。
- 需要撤销先前增广分配才能得到最优配对的最小费用流场景。
- `NULL` 位于 `NOT` 下方时保留 `UNKNOWN`，不会被当作 `TRUE`。
- 零行页、多条联合限制交集，以及 `math.MaxUint64` 行数。
