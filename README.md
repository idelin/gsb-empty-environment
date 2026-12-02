# qstats：查询规划器统计信息与基数估计包

`qstats` 是一个**零外部依赖**（仅 Go 标准库）的可导入 Go 包，为 SQL 查询优化器提供从样本流构建统计信息、以及对单值/范围/IN/NULL/空值安全比较/多列合取析取谓词计算选择率与基数的能力。它针对省市、品牌型号等强相关列做了联合 MCV、函数依赖度（FD）与指数衰减相关修正，避免纯单列独立性假设导致的数量级偏差。

- 包目录：`qstats/`，导入路径：`prescreen.local/ps-0fd6a74862/qstats`（将 `qstats/` 目录拷入任意模块即可使用）。
- 运行环境：Go 1.22+（当前开发验证使用 Go 1.27）。

## 能力清单

- 单列统计：高频值列表 MCV（精确计数、确定性排序）、去除 MCV 后的等深直方图（桶内线性插值）、NULL 比例、HyperLogLog NDV（FNV-1a + SplitMix64 混合，精度 4–18，含小基数线性计数修正与 Merge）。
- 多列统计：任意列元组的联合 MCV 组合（精确计数）、联合 HLL NDV、有向函数依赖度矩阵 `FD[i][j] ∈ [0,1]`（按 A 值分组后主导 B 值的行权重一致性；`city → province`、`model → brand` 这类依赖趋近 1）。
- 谓词估计：`=`、`<>`、`<`、`<=`、`>`、`>=`、`BETWEEN`、`IN`、`IS NULL`、`IS NOT NULL`、`IS NOT DISTINCT FROM`、`IS DISTINCT FROM`、两列间空值安全比较，以及任意 `AND/OR/NOT` 树。
- 估计机制：跨直方图桶精确线性插值、MCV 精确命中并从直方图路径扣除（不重复计数）、整数列严格不等式按整步归一化、非 MCV 点/IN 成员按桶内不同值密度估计。
- 相关修正：合取估计在独立性乘积与“联合 MCV 精确命中 + 残差直方图率”模型之间，按 FD 度 `d` 做指数衰减混合 `w_ind = exp(-λ·d)`（默认 `λ=3`，可 `Catalog.SetCorrDecayLambda` 调整），并以最小合取边际为上界，最终统一裁剪到 `[0,1]`。
- 析取：原子叶子按包含-排斥（inclusion-exclusion）展开，每个子集都走相关感知的合取引擎；同列多个等值/IN 自动合并为交集/并集约束。
- 安全不变量：所有选择率保证 `0 ≤ sel ≤ 1`（NaN 归一为 0）；`AND` 不超过任一支、`OR` 不小于任一析取支；范围扩大单调不减/不增。

## 快速开始

```go
package main

import (
	"fmt"

	"prescreen.local/ps-0fd6a74862/qstats"
)

func main() {
	rows := []qstats.Row{
		{"province": "广东", "city": "广州"},
		{"province": "广东", "city": "广州"},
		{"province": "广东", "city": "深圳"},
		{"province": "浙江", "city": "杭州"},
	}

	// 默认配置：MCV=128、直方图桶=32、HLL p=14、联合 MCV=256；
	// 未显式指定 JointGroups 时自动为所有列对构建联合统计。
	cat, _ := qstats.BuildCatalog(rows, qstats.DefaultConfig())

	pred := qstats.And(
		qstats.Eq("province", "广东"),
		qstats.Eq("city", "广州"),
	)
	sel, _ := cat.Selectivity(pred)          // 选择率 ∈ [0,1]
	card, _ := cat.Cardinality(pred, int64(len(rows))) // 估计行数
	fmt.Println(sel, card)
}
```

也可以用流式构建器逐行喂样本（例如从游标/通道读取）：

```go
col := qstats.NewColumnBuilder("city", qstats.WithMCVSize(128), qstats.WithHistBuckets(32))
for v := range sampleStream {
	col.Add(v) // nil 自动计入 NULL
}
cs := col.Finish() // *qstats.ColumnStats

joint := qstats.NewJointBuilder([]string{"province", "city"}, qstats.WithJointMCVSize(256))
for _, t := range tuples {
	_ = joint.Add(t) // t 的长度必须与列数一致
}
js := joint.Finish() // *qstats.MultiColumnStats，含 FD 矩阵

cat := qstats.NewCatalog()
cat.AddColumn(cs)
cat.AddJoint(js)
```

## 谓词构造器

| Go API | SQL 含义 |
| --- | --- |
| `qstats.Eq(c, v)` / `qstats.Ne(c, v)` | `c = v` / `c <> v`（NULL 不匹配） |
| `qstats.Lt/Le/Gt/Ge(c, v)` | 有序范围比较 |
| `qstats.Between(c, lo, hi)` | `c BETWEEN lo AND hi`（闭区间） |
| `qstats.In(c, vs...)` | `c IN (...)` |
| `qstats.IsNull(c)` / `qstats.IsNotNull(c)` | `c IS [NOT] NULL` |
| `qstats.NotDistinctFrom(c, v)` | `c IS NOT DISTINCT FROM v`（`v=nil` 等价 `IS NULL`） |
| `qstats.DistinctFrom(c, v)` | `c IS DISTINCT FROM v`（`v=nil` 等价 `IS NOT NULL`） |
| `qstats.ColNotDistinct(a, b)` / `qstats.ColDistinct(a, b)` | 两列间空值安全比较（走联合统计） |
| `qstats.And(...)` / `qstats.Or(...)` / `qstats.Not(p)` | 合取 / 析取 / 否定 |

## 估计方法要点

列统计严格满足行分区恒等式：

```
N = NullCount + MCV.Mass + Histogram.Total
```

- **MCV 精确命中扣除**：等值/IN/范围先扫描 MCV 条目累加精确计数；直方图只覆盖删除 MCV 后的行，且非 MCV 点查询在桶内密度为 `Bucket.Count / Bucket.NDV`，MCV 值的点密度强制为 0，保证不重不漏。
- **跨桶线性插值**：桶 `[Lo, Hi]` 与查询区间 `[L, R]` 部分重叠时，贡献 `Bucket.Count × clamp(dist(OL,OR)/dist(Lo,Hi))`；完全覆盖取桶深度，无重叠为 0。数值域用浮点坐标，字符串域用大整数字节序坐标。
- **NULL 与空值安全语义**：每个条件先合成“NULL 行是否满足”的布尔策略，再叠加非 NULL 值过滤；`IS NULL`、`IS NOT DISTINCT FROM NULL` 直接取 `NullFraction`，全 NULL 数据集下所有估计仍精确落在 `{0,1}`。
- **FD 与指数衰减修正**：`FD(i→j)` 为每个 `i` 值分组中主导 `j` 值所占行权重；合取时取列组最强有向依赖 `d`。联合 MCV 给出精确匹配质量 `p_joint_mcv` 与覆盖率 `M`，残差用各列直方图匹配率的乘积建模：

  ```
  p_joint_model = p_joint_mcv + (1 - M) * Π histRate_i
  w_ind         = exp(-λ · d)
  sel           = clamp01(min(w_ind * Π sel_i + (1 - w_ind) * p_joint_model, min_i sel_i))
  ```

  `d≈0`（独立列）时完全信任精确边际乘积；`d≈1`（强相关）时联合 MCV/FD 模型主导，独立假设权重指数衰减到 `e^{-λ}`。

## 测试与验证

```bash
go test ./... -count=1        # 16 个测试，全部通过
go run ./cmd/qstatsdemo       # 打印三类数据集的 true / 独立假设 / 修正估计对比
```

测试覆盖（`qstats/*_test.go`）：

- 白盒：HLL 10 万去重误差 < 1%、线性插值与桶重叠精确值、区间交集、完美 FD=1 与独立列 FD≈0.06、行分区恒等式、规范键归一化。
- 倾斜分布（20 万级 Zipf 式 `uid` + 高斯 `amount` + 偏斜渠道）：MCV 等值/IN 零误差，范围/插值绝对误差 ≤ 0.004。
- 强相关（省市、品牌型号、数值 `pid/cid`）：合法组合修正后相对误差通常 < 6%（绝对误差 ≤ 0.003），而独立假设低估 3–4 倍；不可能组合修正估计 ≤ 0.001（独立假设可达 0.02）；并断言修正误差显著小于独立误差。
- 全 NULL 边界：14 个谓词用例与 500 个随机谓词树全部与暴力扫描一致且不越界。
- 单调性/不变量：范围边界网格 + 3500 次随机 `AND/OR` 检查 `AND≤支`、`OR≥支`、范围单调；1000×3 数据集随机谓词模糊测试保证无 panic、无 NaN、结果恒在 `[0,1]`。
- 流式与切片构建一致性、`Cardinality` 范围、未知列/元组宽度错误。

`cmd/qstatsdemo` 的代表性结果（120k 强相关样本，固定随机种子）：

```
广东 AND 广州   true=0.0607  independence=0.0182  corrected=0.0586
华为 AND Mate60 true=0.0922  independence=0.0257  corrected=0.0889
江苏 AND 杭州   true=0.0000  independence=0.0098  corrected=0.0005  (不可能组合)
```

## 代码布局

| 文件 | 职责 |
| --- | --- |
| `qstats/value.go` | 标量类型、规范键、跨类型比较与线性插值坐标 |
| `qstats/hll.go` | HyperLogLog  sketch（构建/计数/Merge） |
| `qstats/mcv.go` | 单列 MCV 选择与精确查找 |
| `qstats/histogram.go` | 等深直方图、桶与跨桶线性插值、区间求交 |
| `qstats/column.go` | `ColumnStats` / `ColumnBuilder` / 选项 / `Validate` |
| `qstats/joint.go` | `MultiColumnStats` / `JointBuilder` / 联合 MCV / FD 矩阵 |
| `qstats/predicate.go` | 谓词 AST 与构造器 |
| `qstats/cond.go` | 同列条件归一化、MCV+直方图联合估计 |
| `qstats/catalog.go` | `Catalog`、`BuildCatalog`、选择率/基数引擎与指数衰减修正 |
| `cmd/qstatsdemo/main.go` | 三类数据集对比演示 |

---

## 原始任务说明

SQL 查询优化器若仅依赖单列独立性假设估算复合谓词选择率，会在高度相关列（如省市、品牌型号）上出现数量级偏差，导致选错连接顺序与物理算子。请为查询规划器实现可导入的 Go 统计信息构建与基数估计包（无外部依赖）。包需从样本流构建单列高频值列表（MCV）、去除 MCV 后的等深直方图（Equi-Depth Histogram）、NULL 比例与 HyperLogLog 唯一值计数（NDV），同时支持多列联合 MCV 与函数依赖度（Functional Dependency）统计；对等值、范围、IN、IS NULL、IS NOT DISTINCT FROM 及多列合取/析取谓词计算选择率时，须精确执行跨直方图桶线性插值、MCV 精确命中扣除以及基于多列依赖度的指数衰减联合修正，避免出现大于 1 或小于 0 的非法估算。通过倾斜分布、强相关多列及全 NULL 边界数据集测试验证估算误差界与单调性不变量。
