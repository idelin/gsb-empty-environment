# GSB Tensor Stats

零第三方依赖的 C++20 对称正定（SPD）矩阵流式统计库，面向扩散张量影像、协方差漂移检测和分布式分片聚合。核心提供加权 Log-Euclidean 均值、归一化总测地离散度、可合并分片状态和二进制状态编解码；另提供满足任意可逆合同协变的 Affine-Invariant Riemannian（AIRM/Karcher）求解器。

## 数学定义

给定流样本 `X_i ∈ S^{n++}` 和正权重 `w_i`，令：

```text
L_i       = Log(X_i)
W         = Σ_i w_i
μ_Log     = Σ_i w_i L_i / W
M_LE      = Exp(μ_Log)
D_LE      = (Σ_i w_i ||L_i - μ_Log||_F²) / W
D_LE_sum  = Σ_i w_i ||L_i - μ_Log||_F²
```

`D_LE` 是归一化加权总测地离散度，因此全局权重同比例缩放不改变它；`D_LE_sum` 是未归一化加权平方距离和，会随权重同比例缩放。

分片状态保存 `count`、`weight_sum`、加权对数均值和 Welford 中心化矩。两个分片按加权矩公式合并：

```text
μ   = (W_a μ_a + W_b μ_b) / (W_a + W_b)
M2  = M2_a + M2_b + W_a W_b / (W_a + W_b) ||μ_a - μ_b||_F²
```

因此分片归并与单遍顺序统计在数学上同源，浮点差异仅来自求和顺序。

## 变换性质与重要口径

普通 Log-Euclidean 均值是精确的对数欧氏均值，具有以下性质：

| 同步变换 | Log-Euclidean 结果 | 离散度 |
| --- | --- | --- |
| 正标量 `X_i -> c X_i` | `M -> c M` | 不变 |
| 全体取逆 `X_i -> X_i^{-1}` | `M -> M^{-1}` | 不变 |
| 全局权重 `w_i -> a w_i` | 均值不变 | 归一化 `D_LE` 不变 |
| 正交合同 `X_i -> Q^T X_i Q` | `M -> Q^T M Q` | 不变 |

需要特别注意：**普通 Log-Euclidean 均值一般不满足任意可逆线性合同 `X_i -> A^T X_i A` 的协变性**。这是矩阵对数与一般合同变换不交换导致的数学性质，不是数值实现缺陷；它只对正交合同精确协变。若验收中的“合同变换”指任意 `A ∈ GL(n)`，应使用本库的 `compute_affine_invariant`：

```cpp
gsb::tensor_stats::AffineInvariantResult airm;
gsb::tensor_stats::compute_affine_invariant(
    pointers.data(), matrices.size(), weights.data(), n, airm);
// airm.mean 满足 airm(A^T X_i A) = A^T airm(X_i) A
// airm.dispersion 在任意合同、取逆、正标量和全局权重缩放下不变
```

`tests/test_tensor_stats.cpp` 对随机非正交可逆 `A`、随机逆、标量缩放和权重缩放执行了完整契约检查；Log-Euclidean 测试覆盖正交合同、取逆、标量、权重、1–20 阶随机维度、16 阶 1e10 条件数病态输入、7 分片合并和状态编解码。

## 构建与测试

要求 C++20 编译器和 CMake ≥ 3.16；不需要 Eigen、Boost、BLAS 或其他第三方包。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
./build/tensor_stats_example
./build/tensor_stats_benchmark 1000000 16
```

当前自测在 Apple clang 21 / arm64 上全部通过，关键误差输出包括：

```text
[qr16] reconstruction residual=1.866e-15
[qr16] log agreement with Jacobi rel err=2.067e-13
[le/orthogonal] mean rel err=1.977e-13 disp abs err=9.237e-14
[le/inverse]    mean rel err=1.897e-14 disp abs err=2.203e-13
[le/scale]      mean rel err=2.246e-14 disp abs err=2.842e-14
[le/weights]    mean rel err=6.752e-16 disp abs err=6.395e-14
[merge/stream]  n=16 count=256 mean rel err=1.617e-15 dispersion abs err=1.262e-11
[merge/codec]   mean rel err=0.000e+00 dispersion abs err=0.000e+00
[airm/congruence] mean rel err=1.336e-14 disp abs err=9.237e-13
[airm/inverse]    mean rel err=2.903e-13 disp abs err=3.055e-13
[airm/scale]      mean rel err=2.323e-13 disp abs err=4.263e-13
All tensor statistics tests passed.
```

变换契约测试使用中心在单位尺度、条件数约 1e4 的随机 SPD 流以隔离双精度变换舍入；专门的病态测试使用条件数达 1e10 的稠密/对角近奇异输入，验证返回状态、有限性、严格对称性和可求逆性，不产生 NaN/Inf。

## CMake 集成

源码树直接集成：

```cmake
add_subdirectory(path/to/gsb-tensor-stats)
target_link_libraries(my_stream_processor PRIVATE gsb::tensor_stats)
```

安装后使用：

```bash
cmake --install build --prefix /opt/gsb-tensor-stats
```

```cmake
find_package(gsb_tensor_stats 1.0 REQUIRED)
target_link_libraries(my_stream_processor PRIVATE gsb::tensor_stats)
```

## 流式 API 示例

```cpp
#include "gsb/tensor_stats/tensor_stats.hpp"

using namespace gsb::tensor_stats;

LogEuclideanStream stream(16);
for (const Matrix& tensor : stream_source) {
  Status status = stream.add(std::span<const double>(tensor), weight);
  if (status != Status::Ok) {
    // Status::NonFiniteInput / NotPositiveDefinite / InvalidWeight ...
  }
}

StatisticsResult stats;
if (stream.compute(stats) == Status::Ok) {
  // stats.mean: row-major n*n, 每个对称位置写入相同 bit pattern
  // stats.dispersion: 归一化 D_LE
  // stats.dispersion_sum: 未归一化 M2
}
```

原始指针输入使用 `add_raw(matrix, n * n, weight)`，避免与 span 重载歧义。

### 分片合并与传输

```cpp
LogEuclideanStream shard_a(n), shard_b(n);
// ... 各分片独立 add ...
LogEuclideanStream merged(n);
merged.merge(shard_a);
merged.merge(shard_b);

LogEuclideanState state = shard_a.export_state();
auto bytes = encode_log_euclidean_state(state);
// 通过网络/消息队列发送 bytes；接收端：
LogEuclideanState received;
decode_log_euclidean_state(std::span<const std::byte>(bytes), received);
LogEuclideanStream remote(n);
remote.import_state(received);
merged.merge(remote);
```

## 数值与资源实现

- 所有输入先做有限性和正权重校验，并防御性对称化。
- 动态维度使用循环 Jacobi 对称特征分解；`n == 16` 使用编译期固定的 Householder 三对角化 + 隐式位移 QL 快路径。
- `Log` 由谱分解 `V diag(log λ) V^T` 计算；最终均值通过对平均对数矩阵做对称 `Exp` 得到，特征值恒为正，输出上下三角逐元素写为同一值。
- 累积使用加权 Welford 矩和 `long double` 累加；本平台 `long double` 与 `double` 同宽时，合并公式仍提供额外的结合稳定性。
- 不保存任何历史矩阵；n=16 时累加器与复用工作缓冲约 6.3 KB，基准进程峰值 RSS 约 1.8 MB，远低于 16 MB 约束。
- 基准程序输出墙钟吞吐、线程 CPU 吞吐、状态字节和峰值 RSS：

```bash
./build/tensor_stats_benchmark 1000000 16
```

在被多任务共享的主机上，墙钟吞吐会受调度和负载影响；`cpu_throughput_per_s` 用于观察单核算法成本。

## 仓库结构

- `include/gsb/tensor_stats/tensor_stats.hpp`：公共 API。
- `src/matrix_math.*`：对称 Jacobi、Log/Exp/逆、合同乘法。
- `src/fixed_qr.hpp`：16 阶固定维度 QR-Log 快路径。
- `src/log_euclidean_stream.*`：流式 Welford、状态合并、编解码。
- `src/invariant_mean.*`：AIRM 加权均值、线搜索和变换工具。
- `tests/test_tensor_stats.cpp`：属性、解析值、病态、合并、编解码测试。
- `bench/benchmark.cpp`：吞吐与内存基准。
- `examples/basic.cpp`：最小用法。
- `cmake/gsb_tensor_statsConfig.cmake.in`：安装包配置。
