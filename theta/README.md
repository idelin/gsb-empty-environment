# Theta Sketch（Go 标准库实现）

Apache DataSketches 架构中的 KMV Theta Sketch：64 位哈希最小集合维护、动态
`theta` 收缩、跨不同 `k` 的 `Union / Intersection / AnotB` 集合代数、基于
`theta` 的基数估计与标准差置信区间，以及紧凑二进制序列化。**仅依赖 Go
标准库**。

## 导入

规范路径（包名 `theta`）：

```go
import theta "prescreen.local/ps-9e30909d60/theta"
```

模块根目录还提供了同名 facade（`theta_facade.go`），因此
`import "prescreen.local/ps-9e30909d60"`（包名也是 `theta`）可直接使用同一套
API（类型为别名，完全互通）。

## 快速使用

```go
s := theta.New(12)                 // lgK=12 -> k = 2^12 = 4096，默认种子 9001
s.UpdateString("user:10086")      // 也可 UpdateBytes / UpdateUint64 / Update(any)
s.UpdateHash(h)                    // 直接注入 64 位哈希（算子级接口）

fmt.Println(s.Estimate())          // 基数估计 m / theta；精确模式下即 Count
lo, hi := s.ConfidenceInterval(2)  // ±2 标准差（约 95%）

a := theta.New(10); b := theta.New(12) // 允许不同 k
a.UpdateString("x"); b.UpdateString("x")

u := theta.Union(a, b)             // A ∪ B，结果 k = 2^max(lgK)
i := theta.Intersection(a, b)      // A ∩ B；零交集返回空 Sketch，Estimate=0
d := theta.AnotB(a, b)             // A \ B

data, _ := u.MarshalBinary()       // 紧凑小端二进制（含 magic/版本/CRC32）
restored, _ := theta.Deserialize(data)
```

 fluent 形式：`a.UnionWith(b)`、`a.IntersectWith(b)`、`a.AnotBWith(b)`。

## 数学模型

- **哈希归一化**：`Hash64` 为 MurmurHash3 x64_128 的 h1（完整 avalanche），
  `Unit(h) = float64(h) / 2^64` 把 64 位哈希单调映射到归一化坐标，行为等同
  `[0,1)` 上的均匀随机变量。
- **KMV 最小集合**：容量 `k = 2^lgK`。前 `k` 个不同哈希全部保留且 `theta=1`
  （精确模式，估计即计数）；第 `k+1` 个不同哈希到达后进入采样模式，用最大堆
  维护 `k` 个最小哈希，新哈希仅当小于当前最大值（第 `k` 小）时替换堆顶，
  `theta` 同步收敛为该截断哈希的归一化坐标并单调收缩。重复元素（含被淘汰
  边界值的重复出现）通过保留集 O(1) 去重，不会膨胀基数。
- **集合代数 Theta 规则**：对候选哈希集 `C`（并集=两边保留集合并去重；交集=
  两边共有；差集=A 有 B 无），结果截断坐标取
  `cut = min(thetaHashA, thetaHashB, C[kR-1])`，等价于题目要求的
  `thetaR = min(thetaA, thetaB, k-th smallest)`（`kR = 2^max(lgKA,lgKB)`）。
  结果仅保留 `h <= cut` 的候选哈希；候选为空（空集/零交集）时返回
  `theta=1、零条目、Estimate=0` 的空 Sketch。所有结果本身仍是合法 Sketch，可
  任意嵌套。
- **估计与置信区间**：
  - Theta 估计（DataSketches 约定）：`N̂ = m / theta`（`theta=1` 时为 `m`）。
  - 精确无偏 KMV 估计：`N̂_KMV = (m-1)/theta`；满容量时 `m=k`，由
    `theta ~ Beta(k, n-k+1)`、`E[1/theta] = n/(k-1)` 得 `E[(k-1)/theta]=n`。
  - 相对标准误差采用 delta 方法/阈值采样方差：
    `RSE ≈ sqrt((1-theta)/m)`；满 Sketch 退化为 `≈ 1/sqrt(k)`（与
    DataSketches 的 `1/sqrt(k-1)`、KMV 上界 `1/sqrt(k-2)` 一致），选择性交/差
    结果保留条目少时自动放宽。
  - `LowerBound(z) = max(0, N̂ - z·N̂·RSE)`，`UpperBound(z) = N̂ + z·N̂·RSE`；
    `z=1/2/3` 分别约对应 68%/95%/99.7% 高斯置信区间。

## 二进制格式

小端、紧凑、自描述，布局与 Apache DataSketches compact Theta 线格式的约定一致
（定长头 + 连续 64 位哈希数组），并加入 magic/版本/CRC32 以便安全演进与
损坏检测：

| 偏移 | 长度 | 字段 |
|---:|---:|---|
| 0 | 4 | magic `THT1` |
| 4 | 1 | 格式版本（=1） |
| 5 | 1 | flags（bit0 采样态，bit1 有序） |
| 6 | 1 | lgK |
| 7 | 1 | 保留 |
| 8 | 8 | seed（uint64 LE） |
| 16 | 8 | thetaHash（uint64 截断坐标；`^uint64(0)` 表示 theta=1） |
| 24 | 8 | theta（float64 位模式，缓存 `Unit(thetaHash)`） |
| 32 | 4 | 条目数 m（uint32 LE） |
| 36 | 8m | 升序唯一哈希（uint64 LE） |
| 36+8m | 4 | 前述全部字节的 CRC32-IEEE（LE） |

实现了 `encoding.BinaryMarshaler` / `encoding.BinaryUnmarshaler`，并提供
`Serialize` / `Deserialize`。

## 验证

```bash
go test ./... -count=1 -v
go test ./theta -run TestMonteCarlo -v
go test -race ./...
go test ./theta -bench=. -run='^$'
```

测试覆盖（`theta/*_test.go` 与根 `facade_test.go`）：

- 哈希确定性/种子敏感性、`[0,1)` 均值与 16 桶卡方均匀性、20 万键零碰撞；
- 精确模式计数、重复去重、全部元素类型、`lgK` 边界校验；
- 手工构造哈希逐次验证溢出淘汰、边界并列、theta 单调收缩与 `theta≈k/n` 尺度；
- 以朴素集合为预言机的 Union/Intersection/AnotB 精确条目与基数（含异 k）；
- `(A∩B)∪(A\B)=A`、`(A∪B)\B=A\B`、`(A∪B)∩A=A`、`(A\B)∩B=∅` 嵌套恒等式；
- 空 Sketch、nil、不相交零交集的全部边界；
- 序列化往返、空/精确/收敛态、魔数/版本/长度/CRC 损坏拒绝、反序列化后仍可集合运算；
- 蒙特卡洛 RSE 与置信覆盖（固定种子，结果可复现）。

一次代表性运行（`k=256,n=50000,64` 次独立试验）：经验 RSE `0.0656` vs 理论
`1/√k=0.0625`，均值偏差 `+0.77%`，2σ 覆盖 `60/64`、3σ `64/64`；
`k=1024,n=200000,40` 次：经验 RSE `0.0344` vs `0.0312`，2σ 覆盖 `37/40`。
大规模受控重叠集合的 24 次蒙特卡洛中，并/交/差及嵌套恒等式聚合偏差均在
`±1.6%` 以内，经验 RSE 3.3%–5.5%，自适应 2σ 区间对交/差结果覆盖 46–47/48。

## 约束与说明

- 参与集合运算的 Sketch 必须使用相同种子与哈希函数（默认均为 `DefaultSeed`）；
  不同哈希空间的哈希值不可直接做集合交并差。
- `Sketch` 非线程安全；分布式场景下各分片独立构建 Sketch，再用 `Union` 逐层
  合并即可（每次合并仅处理各 Sketch 保留的 ≤k 个哈希，与原始用户量无关）。
- 64 位哈希碰撞概率约 2^-64；包按 DataSketches 惯例以哈希相等作为元素同一性
  （碰撞影响可忽略）。
