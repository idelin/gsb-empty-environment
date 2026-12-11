# GSB Pairwise Statistics

零外部依赖的 C++20 金融跨资产双变量流统计库。提供带权流式接入、tie-aware
秩相关、上下尾依赖系数、Kendall tau-b，以及可直接合并的分片归并接口；同时提供
`O(B²)` 固定状态秩网格内核，用于千万级持续流和 16 MiB 级内存预算。

## 指标口径

每条记录为 `(x, y, weight)`，权重须为有限非负数；非法坐标或权重会被计数并拒绝，
不会产生 `NaN`/`Inf` 系数。

- **加权 Spearman**：对每一路边缘按值排序，同值结使用加权中点秩
  `m_g = B_g + G_g/2`，其中 `G_g` 是结组权重、`B_g` 是此前组权重。以
  `m_g - W/2` 为中心化秩，计算加权 Pearson 相关。单路常值导致秩方差为零时返回
  `0`，所有结果裁剪到 `[-1, 1]`。
- **加权 Kendall tau-b**：精确路径使用 Fenwick 树计算带权一致/不一致对，并按 x/y
  同值结做 tau-b 修正。秩网格路径输出网格级 binned tau-b。
- **上下尾系数**：默认尾质量 `alpha=0.05`。按加权中点秩选择低端
  `m/W <= alpha` 和高端 `m/W >= 1-alpha` 的结组；若离散数据使阈值未选中任何组，
  则回退到该侧最极端的非空结组。主输出采用对称尾重叠系数
  `lambda_L = 2 J_L / (A_xL + A_yL)`、`lambda_U = 2 J_U / (A_xU + A_yU)`；
  `lower_tail_given_x/y` 与 `upper_tail_given_x/y` 同时给出方向条件估计。
  对无结、等权且两侧尾质量一致的连续数据，主系数退化为通常的条件尾依赖系数。

该定义保证：

- 对 x/y 分别施加严格单调递增变换后，排序、同值关系和秩单元不变；
- 交换 x/y 后所有对称输出不变；
- 两路同时取反时，`lower_tail(-x,-y) == upper_tail(x,y)`，反之亦然；
- 全局正权重缩放只改变内部归一化尺度，不改变系数；
- 精确累加器合并分片与单遍接入具有相同记录顺序和计算路径；
- 所有系数均为有限值并位于合法区间。

## 两个内核

### `gsb::ExactPairAccumulator`

精确、tie-aware、可合并。保存紧凑 `Sample` 记录，在 `metrics()` 时执行 O(n log n)
排序和统计。适合正确性基准、中小规模流和分布式分片归并。

```cpp
#include <gsb/weighted_stats.hpp>

gsb::ExactPairAccumulator stats(0.05);
stats.add(1.2, 2.4, 1.0);
stats.add(3.1, 4.2, 0.75);

const gsb::Metrics m = stats.metrics();
// m.spearman, m.kendall_tau_b, m.lower_tail, m.upper_tail

gsb::ExactPairAccumulator global;
for (const auto& shard : shards) {
    global.merge(shard);
}
const gsb::Metrics merged = global.metrics();
```

`merge(const ExactPairAccumulator&)` 追加全部分片样本；`merge(ExactPairAccumulator&&)`
支持移动合并。分片按任意顺序合并在数值容差内一致；按连续分片顺序合并时与单遍
记录顺序完全一致。

### `gsb::RankGridMonitor`

固定内存秩网格内核。默认请求 `grid_bins=1024`，内部使用奇数维 `1025×1025`
网格；校准块选择为不小于约 4 倍维数的奇数倍块。网格边来自校准流的对称顺序统计
记录，因此严格递增非线性变换保持单元索引，同时取反产生严格的行列反转映射。

```cpp
gsb::Options options;
options.tail_mass = 0.05;
options.grid_bins = 1024;

gsb::RankGridMonitor monitor(options);
for (const auto& sample : stream) {
    monitor.add(sample.x, sample.y, sample.weight);
}
const gsb::Metrics m = monitor.metrics();
```

每条记录的热路径只做两次二分查找、一次网格权重累加；常驻状态为
`O(grid_bins^2)`，与到达条数无关。该内核用于千万级持续流的 16 MiB 内存预算；
需要观测级精确秩统计和分片归并时使用 `ExactPairAccumulator`。

## CMake 集成

要求 CMake ≥ 3.20、支持 C++20 的编译器（已用 Apple Clang 21 验证）。无第三方
依赖。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

在自己的 CMake 项目中通过子目录链接：

```cmake
add_subdirectory(path/to/gsb)
add_executable(my_stream_app main.cpp)
target_link_libraries(my_stream_app PRIVATE gsb::stats)
```

也可以安装后使用导出目标：

```bash
cmake --install build --prefix /opt/gsb
```

```cmake
find_package(GsbStats REQUIRED)
target_link_libraries(my_stream_app PRIVATE gsb::gsb_stats)
```

## 命令行

输入支持 `x,y[,weight]` 或空白分隔；`#` 开头的行和空行被跳过。

```bash
printf '1,2,1\n2,4,1\n3,6,1\n4,8,1\n' | ./build/gsb_cli --tail 0.25
./build/gsb_cli --bounded --bins 1024 data.csv
```

输出为 JSON，包含上下尾系数、Spearman、Kendall tau-b、方向条件尾系数、计数和
状态字节数。

## 验证结果

内置 `gsb_property_tests` 覆盖：

- 完全正/负相关的精确值；
- 大量同值结、单路常值、空流和非法输入；
- 16 种 x/y 独立变换组合：恒等、`log`、缩放 `exp`、三次幂；
- 交换两路、两路同时取反、权重 `1e-12` 到 `1e100` 缩放；
- 乱序到达、7 分片合并和逆序合并；
- `RankGridMonitor` 的变换/对称/取反/权重缩放不变量与状态上限。

测试还把 129 维网格结果与精确引擎交叉比较：强相关数据下 Spearman 偏差小于
`2e-4`、尾系数偏差小于 `0.02`，防止固定网格实现出现统计量累加层级错误。

`ctest` 全部通过；上述不变量断言容差为 `1e-11`，精确路径多种子随机压力的最大
观测误差约为 `5.55e-16`。

在本机（Apple Silicon，Release）运行：

```bash
./build/gsb_bench --n 10000000 --bins 1024 --check
```

一次代表性结果为：

- 摄入 10,000,000 条约 `0.37–0.57 s`，吞吐约 `1.75e7–2.67e7` 条/秒，远高于
  `2e6` 条/秒目标；
- `state_bytes=8,421,552`（约 `8.03 MiB`）；
- `getrusage(RUSAGE_SELF).ru_maxrss` 峰值约 `13,942,784` 字节（约 `13.3 MiB`，
  含指标计算临时内存），低于 16 MB；
- `--check` 在吞吐低于 200 万条/秒或固定状态超过 16 MiB 时返回非零。

## 目录

- `include/gsb/weighted_stats.hpp`：公共 C++20 API；
- `src/weighted_stats.cpp`：精确统计、Kendall、尾系数和秩网格实现；
- `tests/test_properties.cpp`：属性与边界测试；
- `tests/benchmark.cpp`：千万级吞吐/内存基准；
- `examples/cli.cpp`：CSV 流式命令行工具；
- `CMakeLists.txt`：静态库、测试、工具和安装导出。
