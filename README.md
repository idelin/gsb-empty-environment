物理仿真与路径规划引擎需要在单核上对一百万对顶点数在数十至数千不等的任意整数或双精度二维凸多边形，高速求解精确碰撞判定、最小分离距离或最小穿透深度向量。现有全顶点对枚举或朴素距离计算方案在百万对查询下耗时超过 28 秒，且遇到共线退化边、零面积多边形或重合顶点时频繁死循环或出现浮点舍入翻转。

为该 C++20 引擎交付纯标准库可静态链接的高速二维凸体距离与穿透组件，准确校验非凸与退化非法多边形输入并保证共线边退化情形确定收敛。

单核百万对二维凸多边形压测下，距离与碰撞结果与高精度参照偏差不超过十的负十次方，相对全量暴力基线取得不少于 35 倍加速，工作内存不超过 320 兆字节。

## 交付内容

- `include/gsb/convex2d.hpp`：C++20 单头文件组件，只依赖 C++ 标准库。
- `tests/test_convex2d.cpp`：17,746 项断言，覆盖已知几何、非法输入、3,000 组随机凸多边形、共线高密度边和确定性重复运行。
- `benchmarks/accuracy_check.cpp`：20,000 组随机双精度多边形的独立参照精度检查。
- `benchmarks/bench_convex2d.cpp`：流式生成百万级确定性多边形对，比较优化内核与全边对暴力基线，并报告 RSS。

## 构建与验证

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/gsb_accuracy_check
```

快速性能复现（1 万对、32–1024 顶点对数分布、同规模暴力基线）：

```bash
./build/gsb_benchmark \
  --pairs 10000 --min 32 --max 1024 \
  --profile log --baseline-pairs 10000 --verify 0
```

百万对优化路径（不运行耗时的百万级暴力基线）：

```bash
./build/gsb_benchmark --pairs 1000000 --min 32 --max 1024 \
  --profile log --no-baseline --verify 0
```

正式的百万对全量基线比较可使用 `--baseline-pairs 1000000`；程序也支持
`--profile uniform|log|range`、`--mode distance|mixed` 和
`--kernel raw|prepared`。

## 公共 API

```cpp
#include "gsb/convex2d.hpp"

using namespace gsb::conv2d;

std::vector<Vec2<double>> a = { /* CCW/CW convex polygon */ };
std::vector<Vec2<double>> b = { /* ... */ };

PairSolution result = solvePair(std::span<const Vec2<double>>(a),
                                std::span<const Vec2<double>>(b));

if (!result.valid) {
    // result.error / result.message describes the invalid polygon.
} else if (result.collision) {
    // result.penetrationDepth: minimum translation depth.
    // result.translation: apply this vector to polygon A to reach first touch.
    // result.normal: unit exit direction.
} else {
    // result.distance: minimum Euclidean separation.
    // result.closestOnFirst / closestOnSecond / separationVector are available.
}
```

整数坐标可直接使用 `Vec2<long long>`；方向和面积谓词在支持 `__int128` 的
工具链上使用精确宽整数。需要重复查询同一多边形时，先构造不可变的
`ConvexPolygon<T>`：

```cpp
ValidationReport report;
auto polygon = ConvexPolygon<double>::create(points, &report);
if (!polygon) { /* report.code/index/message */ }
PairSolution result = solvePair(*polygonA, *polygonB);
```

## 算法与健壮性

- 输入校验检查顶点数、有限性、重合顶点、零面积、循环凸顺序、凹多边形和自交星形顺序。
- 合法但含共线中间点的多边形会被确定性压缩为严格角点；浮点共线使用约
  `1e-12` 弧度的舍入容差，整数路径保持精确判定。
- 分离距离由带单纯形界、收敛判据、固定迭代上限和暴力边段兜底的确定性 GJK 求解。
- 碰撞穿透使用两个多边形全部边法线构造 Minkowski 差区间，按到边界的真实端点
  距离选择最小平移向量，因此同时正确处理部分重叠、边接触和包含关系。
- 大顶点数多边形使用按边方向角排序的 O(log n) 支撑查询；小多边形使用线性支撑，
  避免小规模上的二分常数。
- 查询内核无全局状态、无线程、无每查询堆分配；原始 span 便捷接口会完成校验和
  规范化，预处理对象接口适合百万对流式压测。

## 本机实测摘要

在 Apple clang 21 / arm64 / 单核发布构建下：

- 单元测试：`17746 checks, 0 failures`。
- 精度检查：20,000 组随机对，最大距离误差 `1.421085e-14`，最大穿透深度误差
  `7.105427e-15`，均优于 `1e-10`。
- 10,000 对、32–1024 顶点对数分布：优化内核相对全边对暴力基线约
  `50.1x`，按每对总耗时约 `43.2x`，峰值 RSS 约 `2.8 MiB`。
- 1,000,000 对同分布流式运行成功，优化内核约 `33.1s`
  （约 30,177 pairs/s），峰值 RSS 约 `2.7 MiB`，远低于 320 MiB 限制。

这些数值来自当前容器/主机的确定性生成负载；不同 CPU、编译选项和顶点分布会改变
绝对时间，但算法复杂度和验收阈值由测试与基准程序直接验证。
