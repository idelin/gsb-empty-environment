# optimizer — 基于 DPccp 的连接重排与物理计划优化器

零外部依赖（仅标准库）的 Go 查询优化器包。在最多 12 张表、任意连通
（无环或含环）连接图上枚举**无叉积的茂密（bushy）连接空间**，联合完成：

- 基于连通子图枚举（**DPccp**，Moerkotte–Neumann）的连接重排；
- 物理算子选择：HashJoin（构建端选择 + 内存溢出惩罚）、
  SortMergeJoin（可利用输入已有排序）、NestedLoopJoin；
- **兴趣序（Interesting Orders）**：同一逻辑子集上按不同物理排序属性
  分别维护帕累托最优计划，可用有序计划消除顶层 Sort；
- 严格的 **SES/TES** 外连接约束：禁止一切与原查询语义不等价的连接树。

## 用法

```go
q := &optimizer.Query{
    Tables: []optimizer.Table{
        {Name: "r", Rows: 1000, Columns: []optimizer.Column{{Name: "a", NDV: 500}}},
        {Name: "s", Rows: 100,  Columns: []optimizer.Column{{Name: "b", NDV: 100}}},
    },
    Joins: []optimizer.JoinEdge{{
        Type:  optimizer.Inner, // 或 optimizer.LeftOuter
        Left:  []int{0},        // 左（外连接时为保留侧）操作数的基表集合
        Right: []int{1},        // 右（外连接时为补 null 侧）操作数的基表集合
        Preds: []optimizer.JoinPred{{
            Left: optimizer.ColumnRef{0, 0}, Right: optimizer.ColumnRef{1, 0},
            Op: optimizer.PredEq,
        }},
    }},
    OrderBy:   []optimizer.ColumnRef{{Table: 0, Column: 0}},
    MemTuples: 10000, // HashJoin 构建端内存预算（元组数），<=0 表示不限
}
plan, err := optimizer.Optimize(q)
```

`Query.Joins` 同时定义**规范化算子树**：按给定顺序自底向上归并，
每个 `JoinEdge` 把恰好覆盖 `Left` 与 `Right` 的两个已形成分量合并为一个
分量；`len(Joins) == len(Tables)-1` 且最终必须覆盖全部表。对 Inner 连接
Left/Right 仅是语法区分；对 LeftOuter，Left 是保留侧、Right 是补 null 侧。

## 逻辑枚举：DPccp + SES/TES

- 查询图：顶点为基表；两张表若共同出现在某个连接的 SES 中则相邻。
- `dpccp.go` 实现经典 DPccp：每个「连通子图 × 连通补集」无序对恰好
  枚举一次（`dpccp_test.go` 与朴素 O(3^n) 枚举做了集合相等性验证）。
- 对每个算子 j：
  - `SES(j)` = 谓词引用到的表集合；
  - `TES(j)` = `SES(j)`（内连接）；左外连接时
    `TES(j) = SES(j) ∪ tables(Left) ∪ tables(Right)`。
- 子计划 S1、S2 可经算子 j 合并，当且仅当：
  1. `TES(j) ⊆ S1∪S2`；
  2. 内连接：`SES(j)` 被 S1、S2 拆分（两侧均非空）——两个方向都会生成；
  3. 左外连接：`S1 == tables(Left)` 且 `S2 == tables(Right)`（**精确匹配**，
     方向固定，保留侧在左）。

规则 3 使「部分补 null 侧」的子计划不可达，从而禁止外连接的交换与
结合等一切非等价重排（保守但可靠；不依赖 null-rejection 分析）。
由于每个算子的 SES 在一棵树中至多被拆分一次，而树有 n-1 个连接节点、
查询有 n-1 个算子，每个算子在任意生成的计划中恰好使用一次。

## 代价公式（抽象元组处理单元，cpuPerTuple = 1）

```
扫描          = rows(table)
过滤选择率    = 等值 1/NDV；范围 1/3；可用 Filter.Selectivity 显式覆盖
等值连接基数  = cardL * cardR / max(NDV_l, NDV_r)（每个等值谓词连乘）
非等值选择率  = 1/3（每个 theta 谓词）
左外连接基数  = max(内连接基数, 保留侧基数)
子集基数      = ∏ 基表基数 × ∏ {sel(j) : TES(j) ⊆ 子集}（仅依赖子集，
               与连接顺序无关，因此子集内的帕累托剪枝是安全的）
Sort(n)       = n·log2(n) + n            （n ≤ 1 时为 0）
NLJ           = costL + costR + cardL·cardR          （保留外侧输入有序性）
HJ            = costL + costR + cardBuild + cardProbe + spill
HJ 溢出惩罚   = 2·(cardBuild+cardProbe)·(cardBuild/MemTuples − 1)，
               仅当 cardBuild > MemTuples > 0（grace-hash 式多趟读写）
SMJ           = costL + costR + cardL + cardR + sortL + sortR
               （输入已提供所需有序性时对应 sort 项为 0）
顶层 Sort     = 计划未提供 OrderBy 有序性时追加 Sort(card)
```

物理算子产生/保持的有序性：Scan 无序；NLJ 保留外侧（左）输入有序性；
SMJ 输出按左连接键有序；HJ 无序。有序性按**前缀语义**满足
（输出按 (a,b) 有序即满足 (a)）。SMJ 的两个输入方向都会枚举，因此
左右键序列两种兴趣序都会被保留。

## 帕累托前沿与并列决胜顺序

同一表子集上，计划 q 支配 p 当且仅当
`cost(q) ≤ cost(p)` 且 q 提供的有序性以 p 的为前缀（q 能服务 p 的所有
下游消费者且代价不更高）。被支配计划丢弃，其余构成帕累托前沿。

同一子集、相同有序性、相同代价下的决胜顺序（`plan.better`）：

1. 显式 Sort 算子更少；
2. 总算子数更少；
3. 计划指纹（规范字符串）字典序更小（保证确定性）。

顶层选择同样先比总代价（含可能的顶层 Sort），再按上述顺序决胜。

## 测试

- `dpccp_test.go`：DPccp 枚举与朴素枚举在随机图（链/星/环/稠密）上集合相等；
- `optimizer_test.go`：链式/星型/环状连接图、外连接重排禁令
  （(R⟕S)⋈T、R⟕(S⋈T)、(R⟕S)⟕T、R⟕(S⟕T) 的算子位置断言）、
  兴趣序消除顶层 Sort、兴趣序被下游 SMJ 复用、HashJoin 构建端选择与
  溢出惩罚、非等值连接只能用 NLJ、非法查询与 12 表上限；
- `exhaustive_test.go`：≤6 表随机查询上与**无剪枝全子集穷举**的
  最优代价逐一比对（同一合法性规则与代价公式下的独立最优性预言机）；
- `eval_test.go`：内置参考求值器，在随机小数据上把规范化算子树与
  最终帕累托前沿中**每一个**计划的执行结果（多重集）逐一比对，
  并验证输出满足 ORDER BY——对 TES/SES 规则语义正确性的可执行验证。
