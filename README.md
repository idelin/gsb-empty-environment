# Z-Set 差分数据流算子库（C++17）

一个零外部依赖、header-only 的差分数据流（Differential Dataflow / DBSP）核心库。
所有集合增删改统一表示为整数重数权重的 Z-Set：插入为 `+1`，删除为 `-1`，
同 `(key, value, time)` 的权重自动合并，合并为 `0` 时删除该单元。
逻辑时间使用二维偏序时间戳 `(epoch, iter)`：

- 偏序：`(e1,i1) <= (e2,i2)` 当且仅当 `e1 <= e2 && i1 <= i2`；
- 最小上界：`lub(a,b) = (max(a.epoch,b.epoch), max(a.iter,b.iter))`；
- 最大下界：`meet(a,b) = (min(...), min(...))`。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
```

所有目标使用 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译。

## 目录

- `include/dd/timestamp.h`：二维偏序时间戳、`lub`、`meet`。
- `include/dd/frontier.h`：`Frontier` / `AntChain`，保持互不可比的最小前沿元素。
- `include/dd/trace.h`：紧凑 Trace、前缀查询、`AdvanceFrontier` 压缩。
- `include/dd/join.h`：双边增量等值连接。
- `include/dd/reduce.h`：通用分组归约、`DistinctReducer`、`CountReducer`。
- `include/dd/zset.h`：Z-Set 基础操作与批量连接/去重辅助函数。
- `include/dd/reachability.h`：`(epoch, iter)` 上的动态有环图可达性。
- `include/dd/dd.h`：聚合头文件。
- `tests/test_main.cpp`：以全量批处理重算为真值的随机化与定向测试。

## Trace 与前沿压缩

`dd::Trace<Key, Value>` 内部按 `Key -> Value -> Timestamp -> Diff` 存储，每个
`(key,value,time)` 只保留一个非零权重。`Prefix(t)` / `PrefixByKey(k,t)` 返回
所有满足 `record.time <= t`（偏序）的记录之和。

`AdvanceFrontier(F)` 先取前沿的逐分量最小元 `a = meet(F)`，再把每个历史时间
`t` 推进到 `lub(t, a)`，最后重新合并同单元权重。因为对任意处于前沿推进范围
内的查询 `q`（存在 `f in F, f <= q`）都有 `a <= f <= q`，所以
`t <= q` 与 `lub(t,a) <= q` 等价，压缩前后的前缀查询完全一致。
前沿按数据流方向单调推进；空前沿表示不可压缩。

```cpp
dd::Trace<int, int> trace;
trace.Add(/*key*/ 1, /*value*/ 10, dd::Timestamp{0, 0}, +1);

dd::Frontier frontier;
frontier.Insert(dd::Timestamp{2, 5});
frontier.Insert(dd::Timestamp{5, 2});
trace.AdvanceFrontier(frontier);          // anchor = (2,2)
auto result = trace.Prefix(dd::Timestamp{2, 5});
```

## 双边增量连接

`dd::DifferentialJoin<Key, LeftValue, RightValue>` 保存左右 Trace。每侧新
增量与另一侧当前全部历史记录连接，输出时间为
`lub(t_left, t_right)`，权重为 `d_left * d_right`。

`AddBatch(left_deltas, right_deltas)` 固定按“先左后右”处理：

1. 左侧增量连接右侧旧历史；
2. 右侧增量连接左侧已包含同批新量的历史。

因此同批次同时间的双边更新恰好覆盖
`L_new x R_old + L_old x R_new + L_new x R_new`，
不会重复计数，也不会漏算。`AdvanceFrontier` 可同时压缩左右输入和输出 Trace。

## 增量分组归约 / Distinct

`dd::DifferentialReduce<Key, Value, Output>` 接收
`Reducer: map<Value, Diff> -> map<Output, Diff>`。某键输入变化时：

1. 收集该键输入时间、历史输出时间和新时间；
2. 对集合做 pairwise `lub` 闭包，得到兴趣时间戳集合；
3. 按时间戳的线性扩展顺序，与当前已落盘输出比较，发射修正权重。

闭包中的最小上界用于处理不可比旧时间戳的重叠。例如同一 distinct 值先后在
`(1,0)` 与 `(0,1)` 插入，二者都不可比，但在 `(1,1)` 处必须合并为一份。

```cpp
auto distinct = dd::DistinctReducer<int>;
dd::DifferentialReduce<int, int, int> reduce(distinct);
reduce.Add(1, 7, dd::Timestamp{1, 0}, +1);
reduce.Add(1, 7, dd::Timestamp{0, 1}, +1);
// Prefix(1,1) 中只有一份 (key=1, value=7, weight=1)
```

## 递归迭代图可达性

`dd::ReachabilityEngine` 在 `(epoch, 0)` 维护累计边 Trace。每个 epoch 对当前
可见图做 BFS 分层；每层传播通过 `DifferentialJoin` 将前沿节点与边连接，再用
Z-Set distinct 去除重复发现：

- 第 `i` 层发现的新节点发射到 `(epoch, i)`；
- 在 `(epoch, stable_iter)` 发射最终修正，删除边导致的旧可达节点会被 `-1`
  撤销，新可达节点补 `+1`。

因此查询 `(epoch, stable_iter)` 等价于对当时累计图做全量 BFS；同时保留了
迭代层次增量输出。测试覆盖自环、双向环、跨层环以及动态删边导致的可达集合收缩。

## 测试真值

测试不依赖被测 Trace 作为真值，而是保留原始增量记录并在原语层面全量重算：

- 乱序二维时间戳下 Trace / Join / Reduce 的前缀结果；
- 同批次双边增删、改值连接；
- `(1,0) + (0,1) -> (1,1)` 等不可比时间重叠；
- 多轮前沿推进及推进后继续写入的查询等价性；
- 动态有环图边增删后的 BFS 真值对比与逐迭代输出。
