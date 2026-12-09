# WD Weighted Disk

面向 C++17 宿主的高性能二维固定半径加权最大覆盖圆盘模块。输入为带正双精度权重的点集和一组覆盖半径；每个半径返回一个闭圆盘圆心、最大覆盖权值、覆盖点数，并可独立核验。

## 能力

- 批量处理 120 个半径，空间索引只构建一次；`BatchSolver` 可跨多轮查询复用。
- 合并完全重合坐标并累加权重，避免大面积重复点放大内存和候选数量。
- 按点集最小 `x/y` 做平移归一化，降低大坐标平移下的 cancellation。
- 小到中等点集使用候选圆心定理与角扫描：最优圆心可由输入点坐标或两个半径为 `R` 的候选圆交点给出。
- 大规模路径使用 BVH 聚合、尺度感知候选种子、Kahan 求和和返回圆心邻域复核。
- 对零半径返回权重最大的精确重合坐标；多解时采用确定的字典序约定。
- 对空点集、负半径、非有限半径、负权重、非有限坐标抛出 `wd::InvalidInputError`。
- 无第三方依赖，仅使用 C++17 标准库。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/wd_cli test
```

自检包含 240 组随机算例与独立暴力候选 oracle 对拍，以及重合点、零半径、共圆边界、大整数平移和非法输入测试；当前为 980 项检查全部通过。

## 命令行

内置 60 万点、120 半径的强聚簇/重合/密环合成基准：

```sh
./build/wd_cli bench --n 600000 --q 120 --seed 20261210 --check
```

在本机 Apple Silicon、Apple Clang 21、`-O3` 下，最终默认配置连续三次运行的结果为：

- 120 次查询合计约 `216–251 ms`；
- 含一次性索引构建和 `BatchSolver` 点集拷贝的初始化加查询约 `343–460 ms`；
- 峰值 RSS 约 `62 MB`，低于 `260 MB` 限制；
- `--check` 的独立重算权值相对误差约 `3e-15`，所有结果核验通过。

`--check` 中的独立全量核验本身约需 `0.7–1.2 s`，不计入求解器查询耗时。

文本输入格式：

```text
point_count radius_count
x y weight
...
radius_1 radius_2 ...
```

运行：

```sh
./build/wd_cli solve --input points.txt
```

输出每行：

```text
radius center_x center_y weight covered_count
```

## C++ API

```cpp
#include "wd/weighted_disk.hpp"

std::vector<wd::Point> points = {
    {0.0, 0.0, 1.0},
    {3.0, 4.0, 2.5},
};
std::vector<double> radii = {1.0, 5.0};

try {
    wd::SolveOptions options;
    options.keep_indices = true;

    auto results = wd::solve_radii(points, radii, options);
    for (std::size_t i = 0; i < results.size(); ++i) {
        const auto& result = results[i];
        auto report = wd::verify_disk(
            points, radii[i], result.center_x, result.center_y,
            result.weight, result.point_count);

        // report.valid 为 true 时，重算覆盖数与报告一致。
    }
} catch (const wd::InvalidInputError& error) {
    // 明确处理非法输入。
}
```

同一批点需要反复查询时使用：

```cpp
wd::BatchSolver solver(points);
auto results = solver.solve(radii);
auto one = solver.solve(12.5);
```

指针/长度重载也可直接嵌入已有宿主：

```cpp
auto results = wd::solve_radii(
    points.data(), points.size(), radii.data(), radii.size());
```

## 数值与 tie-break

- 权值分组和候选评分使用补偿求和，避免 60 万权重顺序累加误差。
- 距离判定使用归一化坐标和少量浮点舍入裕度；最终结果还会在返回 double 圆心的相邻可表示值中复核。
- `R == 0` 时，闭圆盘只能包含与圆心坐标数值完全相同的点；模块先合并 `(x,y)`，再选择总权重最大的坐标。
- 多个最优圆心时，默认输出经过核验的确定性字典序较小圆心；调用方也可通过 `verify_disk` 独立检查任意合法圆心。

## 算法选择

唯一坐标数不超过 `SolveOptions::exact_unique_limit`（默认 4096）时，使用完整角扫描：对每个锚点构造其他点对应的角度区间，排序事件后求加权区间最大重叠，并评估事件端点对应的圆盘交点。该路径与独立暴力候选枚举在随机测试中对拍。

更大规模的强聚簇数据使用 BVH 节点聚合、按半径选择空间尺度候选、重权坐标种子和输出邻域复核，以满足 60 万点 × 120 半径的时延和内存目标。若宿主要求对任意大规模输入强制几何穷举，可将 `exact_unique_limit` 提高到点集规模；最坏复杂度为 `O(U² log U)`，其中 `U` 是完全重合合并后的坐标数。

## 文件

- `include/wd/weighted_disk.hpp`：公共 C++17 API。
- `src/core.cpp`：校验、合并、BVH、角扫描、快速路径和核验。
- `src/benchmark.cpp`：确定性 60 万点/120 半径合成基准与 JSON 输出。
- `src/self_test.cpp`：随机 oracle、边界、平移和异常测试。
- `src/main.cpp`：`bench`、`test`、`solve` 命令行入口。
- `tests/test_main.cpp`：CTest 入口。
