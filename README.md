# 批量加权几何中位数引擎

面向二维带非负双精度权重点簇的高频加权几何中位数求解组件。目标函数为

\[
F(x,y)=\sum_i w_i\sqrt{(x-x_i)^2+(y-y_i)^2}.
\]

组件使用 C++20 和纯标准库实现，提供静态库目标 `gsm_median`，不依赖第三方库、不使用线程。算法针对共线退化、解恰好落在样本点的不可微奇点、大坐标平移和极端权重进行了稳定性处理。

## 目录

- `include/gsm/geometric_median.hpp`：公开 C++20 API。
- `src/geometric_median.cpp`：批量求解内核与静态库实现。
- `tests/test_geometric_median.cpp`：已知退化用例、随机高精度对照和批量复用测试。
- `benchmarks/bench_batch.cpp`：十万点/组批量压测，内含朴素 Weiszfeld 参考循环。
- `CMakeLists.txt`：C++20 静态库、`ctest` 和基准目标。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

严格警告构建已通过：

```sh
clang++ -std=c++20 -O3 -Wall -Wextra -Wpedantic -Werror \
  -Iinclude -c src/geometric_median.cpp
```

## 快速使用

```cpp
#include "gsm/geometric_median.hpp"

std::vector<gsm::Point> points = {
    {0.0, 0.0, 1.0},
    {3.0, 4.0, 2.0},
    {10.0, -2.0, 0.5},
};

gsm::Options options;  // 默认精度与迭代上限
gsm::Result result = gsm::geometric_median(points, options);

if (result.status == gsm::Status::Ok) {
    // result.x, result.y 为几何中位数；result.objective 为加权距离和。
}
```

高频批量场景应复用 `GeometricMedianSolver`，其内部容量会保留并跨组复用：

```cpp
gsm::GeometricMedianSolver solver(100000);

for (const auto& group : groups) {
    gsm::Result result = solver.solve(group);  // group 是 std::span<const gsm::Point>
    // 处理 result...
}

const std::size_t engine_bytes = solver.working_memory_bytes();
```

也可以构造 `std::vector<gsm::GroupView>` 后调用 `solver.solve_batch(groups)`。求解器是单线程、可重入的实例对象；不同线程应使用不同实例。

## 算法要点

- **平移与尺度归一化**：以首个样本为原点做中心化，并用坐标分量最大跨度归一化，避免大平移造成的抵消和条件数恶化。
- **主导权重精确捷径**：若某个非负权重不小于其余权重之和，由三角不等式可直接证明该样本点就是精确几何中位数，直接返回原坐标。
- **共线兜底**：检测共线方向后，将点投影到直线并求加权中位数；随后用 KKT 次梯度条件确认样本点最优性，避免二维 Newton 在秩亏 Hessian 上失效。
- **奇点活跃集处理**：当前点与样本重合时，单独累计奇点权重，并计算其余点的光滑梯度；当
  \(\|\sum_{i\notin S}w_i(z-p_i)/\|z-p_i\|\|\le \sum_{i\in S}w_i\)
  时直接返回该样本点。
- **稳定二阶精修**：加权质心初始化后执行少量安全 Weiszfeld 步，再用精确二维梯度和 Hessian 做阻尼 Newton；对病态特征值加入正则化，大步长使用 Armijo 线搜索和信任上限。
- **尾部数值策略**：接近最优时 Newton 校正引起的目标变化可能低于十万点目标求和的舍入噪声，此时直接接受完整 Newton 校正并以校正步长收敛，避免线搜索把尾步错误缩小。
- **高精度目标值**：返回的目标函数使用 Kahan 补偿求和；测试中的独立参照使用长精度 Weiszfeld/主导权重捷径。

## 批量压测

`bench_gsm` 参数：

```text
bench_gsm [groups] [points-per-group] [mode 0-5] [baseline-groups, -1=all] [baseline-iterations]
```

场景编号：

- `0`：普通二维随机点和随机非负权重。
- `1`：大平移下的精确整数共线点簇。
- `2`：普通云加一个绝对主导高权重奇点。
- `3`：极大坐标平移和跨数量级权重。
- `4`：共线且高权重样本满足次梯度最优条件。
- `5`：按组轮换上述五种场景。

在 Apple Clang 21、Release `-O3`、单核、每组 `100000` 点、`32` 组、基线最多 `1000` 次的本机验证中：

```text
GSM_BENCH mode=5 groups=32 n=100000
optimized_total_ms=59.116792 optimized_per_group_ms=1.847400 scans_per_group=3.218750
status_not_ok=0 active_groups=19 collinear_groups=7
solver_working_mb=3.814697 input_mb=73.242188 max_rss_mb=79.296875
baseline_compared_groups=32 baseline_max_iterations=1000
baseline_total_ms=2837.208375 baseline_per_group_ms=88.662762
baseline_scans_per_group=576.468750
speedup_per_group=47.993274
```

该混合负载下相对简单标量 Weiszfeld 参考循环取得约 `48.0x` 加速；同一共享机器上重复运行约为 `48–54x`，均高于 `25x` 门槛。进程最大 RSS 约 `79.3 MiB`，其中包含基准程序持有的全部 `73.2 MiB` 输入。求解器自身保留的工作数组约 `3.8 MiB`，即组件工作内存为 \(O(\text{最大单组点数})\)，不随批次组数线性增长。流式调用时可逐组喂入数据并复用同一求解器。

精度验证包括：

- `ctest` 中 `157` 项断言全部通过。
- 已知单点、三点共线、大平移共线、共线高权重奇点、二维高权重奇点、等权两点区间等边界用例。
- `24` 组规模 `1200–2400` 的随机/退化簇，与独立高精度参照比较，坐标和目标相对误差均小于 `1e-10`。
- 额外 `32` 个不同种子的 `100000` 点普通簇对照高迭代朴素参照，最大坐标误差约 `3.3e-15`，最大目标相对误差约 `2.2e-14`。

## 集成说明

CMake 消费方可以链接 `gsm_median`：

```cmake
add_subdirectory(path/to/workspace)
target_link_libraries(your_engine PRIVATE gsm_median)
```

或直接链接构建产物 `build/libgsm_median.a`。组件仅使用 C++20 标准库，可静态链接到引擎二进制；不要求联网、包管理器或第三方运行库。
