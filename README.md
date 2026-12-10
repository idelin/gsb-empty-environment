# EwmaCovariance

纯标准库 C++20 多维指数衰减加权协方差模块，面向带不规则时间戳和样本权重的实时风险监控场景。模块为 header-only，不依赖 Eigen、LAPACK 或任何第三方库。

## 交付内容

- `include/ewma_covariance.hpp`：在线累加器、分片合并、对称特征分解、条件数、稳定对数行列式和诊断状态。
- `tests/test_ewma_covariance.cpp`：无外部依赖的属性与回归测试。
- `examples/basic_usage.cpp`：最小使用示例。
- `CMakeLists.txt`：C++20 INTERFACE 目标、`ctest` 和示例目标。

## 构建与验证

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/ewma_demo
```

测试覆盖已知加权协方差、朴素指数加权参考流、时间/特征平移、正比例二次齐次缩放、极端缩放对数行列式、多切片合并、奇异秩诊断和输入校验。当前环境中 `ctest` 全部通过；测试还使用 `-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Werror` 以及 AddressSanitizer/UBSan 验证。

## 统计语义

设样本为 `(t_i, x_i ∈ R^d, w_i ≥ 0)`，`decay_tau = τ > 0`。在终端时刻 `T`，第 `i` 个样本的指数衰减权重为：

```text
q_i(T) = w_i * exp(-(T - t_i) / τ)
```

模块维护加权总体协方差：

```text
W      = Σ q_i
μ      = Σ q_i x_i / W
C      = Σ q_i (x_i - μ)(x_i - μ)^T / W
```

时间间隔直接使用时间戳差值，因此时间基准整体平移不改变任何衰减因子。若使用半衰期 `h`，设置 `decay_tau = h / ln(2)`。

## 快速使用

```cpp
#include <ewma_covariance.hpp>

using Real = long double;
riskstats::EwmaConfig<Real> config;
config.decay_tau = 2.0L;

riskstats::EwmaCovariance<Real> monitor(4, config);

for (const auto& sample : samples) {
    auto result = monitor.add(sample.time, sample.features, sample.weight);
    if (!result) {
        // result.error 可取 DimensionMismatch、InvalidTimestamp、
        // InvalidFeature、InvalidWeight 或 TimeRegression。
        return 1;
    }
}

const auto snapshot = monitor.snapshot();
if (snapshot.diagnostics.status == riskstats::CovarianceStatus::Healthy) {
    const auto& covariance = snapshot.covariance;       // d*d 行主序
    const auto& inverse = snapshot.inverse;           // d*d 行主序
    const Real condition = snapshot.diagnostics.condition_number;
    const Real log_det = snapshot.diagnostics.log_determinant;
} else {
    // RankDeficient 时 rank < d，condition_number = +inf，
    // log_determinant = -inf，inverse 为空；诊断结果确定且可重复。
}
```

`add` 的特征范围可以是 `std::vector<T>`、`std::span<T>`、`std::array<T, N>` 或其他可下标遍历范围；元素会转换到累加器的 `Real` 类型。

整数纳秒时间戳可以保留整数时钟类型，避免超大时间基准在浮点转换中损失间隔：

```cpp
riskstats::EwmaCovariance<long double, std::int64_t> monitor(4, config);
monitor.add(timestamp_ns + epoch_shift_ns, features, weight);
```

## 分片统计与合并

每个 `EwmaCovariance` 本身就是可合并摘要。对连续时间段分别建片后：

```cpp
std::vector<riskstats::EwmaCovariance<long double>> slices;
// 每个 slice 只添加对应时间段的有序样本

std::span<const riskstats::EwmaCovariance<long double>> slice_span(slices);
auto merged = riskstats::EwmaCovariance<long double>::merge(slice_span);
auto merged_snapshot = merged.snapshot();
```

也可以使用 `first.merged_with(second)` 或 `first.merge(second)`。合并要求维度和 `decay_tau` 相同；时间顺序可以任意，合并时会把较早摘要按两个终端时间差衰减到较晚终端。

合并采用加权组统计公式：

```text
W   = W_A' + W_B
μ   = (W_A' μ_A + W_B μ_B) / W
K   = K_A' + K_B + W_A' W_B / W * (μ_A - μ_B)(μ_A - μ_B)^T
C   = K / W
```

其中 `K = W C`。不同分片的平移锚点和缩放坐标会先做仿射变换，再进入上述合并；组间外积严格使用 `Δμ_i Δμ_j`，因此拆片合并与全局有序流具有相同数学定义。

## 数值稳定性设计

- **时间平移不变**：在线更新只计算 `t_i - t_{i-1}`，不使用绝对纪元。测试包含 `std::int64_t` 时间戳整体右移 `10^12` 后的逐位一致检查。
- **特征平移不变**：每个累加器以首个接受样本 `b` 为平移锚点，在 `z = (x - b) / q` 坐标中维护加权均值和中心化交叉积。十亿级静态偏置在 `x - b` 中消去，避免直接累加 `(10^9 + x)(10^9 + x)^T` 后再相减造成的正定丢失。整数偏置场景测试得到逐位相同的协方差和逆矩阵。
- **精确二次齐次缩放**：对任意正数 `s`，数学上 `C(sx) = s² C(x)`、`κ(C(sx)) = κ(C(x))`、`C(sx)^{-1} = s^{-2} C(x)^{-1}`。运行尺度 `q` 会跟踪整体缩放，归一化协方差保持在稳定量级。
- **稳定对数行列式**：特征分解在统一归一化矩阵上进行；若 `C_z = C / q²`，则 `log det C = log det C_z + 2d log q`。即使 `q²` 超出当前浮点类型范围，`log q` 和特征诊断仍可保持有限，不会直接计算会溢出的行列式。
- **对称正定诊断**：每次更新后对称化矩阵；使用确定性 cyclic Jacobi 求对称特征值和特征向量。默认数值秩阈值为 `64 * max(1, d) * ε * λ_max`，也可通过 `EwmaConfig::rank_relative_tolerance` 覆盖（负值表示自动阈值，`0` 表示不施加相对 cutoff）。
- **奇异子空间状态**：常值特征、完全共线或低于数值秩阈值的子空间返回 `CovarianceStatus::RankDeficient`，并给出 `rank`、特征值、确定性阈值、`+∞` 条件数和 `-∞` 对数行列式；此时不构造满秩逆矩阵。

默认 `Real = long double`。在部分 ARM64/macOS 工具链上 `long double` 与 `double` 同为 64 位浮点；上述尺度归一化和稳定对数公式仍可避免主要溢出路径。若调用方先把连续数据加上十亿级偏置并舍入为 `double`，模块无法恢复输入舍入前的信息；随机连续数据测试使用与该输入精度匹配的容差，而整数时间/整数偏置测试验证严格不变性。

## 诊断字段

`Snapshot<T, Time>` 主要字段：

- `available`、`time`、`effective_weight`、`coordinate_scale`
- `mean`：原始特征单位下的加权均值
- `covariance`：原始特征单位下的 `d × d` 行主序协方差
- `normalized_covariance`：尺度归一化坐标中的协方差
- `inverse`：`Healthy` 时的谱分解逆矩阵；秩亏时为空
- `diagnostics`：状态、秩、特征值、条件数、稳定对数行列式和 Jacobi 收敛标志

也可以对任意外部对称矩阵调用：

```cpp
riskstats::Diagnostics<long double> diagnostics =
    riskstats::analyze_covariance(covariance, dimension, config);
```

该模块不是线程安全的；多线程实时写入时应由宿主加锁，或在各线程维护独立累加器后调用 `merge`。
