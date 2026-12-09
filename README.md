# 高维成分数据流式聚合模块

`include/gsb/composition_stream.hpp` 是一个单头文件、C++17、零第三方依赖的成分数据聚合模块。它面向最高 128 维的严格正成分向量，提供增量更新、任意分片合并、确定性错误、二进制状态序列化，以及经过数值约束的成分中心、CLR 协方差和成分距离输出。

## 能力边界

- 动态维度 `1..=128`，热路径使用栈上定长数组和 `O(D^2)` 状态。
- 输入为行主序 `const double*`；`addBatch` 可一次消费连续的 `N × D` 矩阵。
- 每条样本先做样本内尺度无关的对数比变换，因此整行乘以任意正有限因子不改变数学输出。
- 充分统计量仅包含样本数、CLR 和向量与 CLR 外积和；合并是可加的，支持任意分片拓扑和重复序列化往返。
- 协方差输出对称，并通过谱稳定、零和子空间投影和对角重建保持零行列和与半正定结构。
- `componentDistanceMatrix()` 返回由 CLR 协方差导出的 D×D 欧氏型成分度量；`groupCenterDistanceMatrix()` 另提供组/分片中心之间的 Aitchison 距离矩阵。
- 对非有限值、非正分量、空指针、维度错误、损坏状态和校验和错误返回明确的 `Status`；抛异常包装器使用 `CompositionError`。

## 数学定义

对一条严格正样本 `x = (x_0,...,x_{D-1})`，模块使用等价于 CLR 的对数比坐标：

```text
a_j = log(x_j) - log(x_0)
z_j = a_j - mean(a)
    = log(x_j) - mean_k(log(x_k))
```

若 `x` 被缩放为 `s x`，则 `log(s x_j) - log(s x_k) = log(x_j) - log(x_k)`；实际日志内核使用位提取和区间多项式，避免极端指数下的 `frexp`/`log` 开销和下溢。

设流式累计量为：

```text
n   = 样本数
L   = Σ z_n
Q   = Σ z_n z_n^T
m   = L / n
```

默认样本协方差（`ddof = 1`）为：

```text
C = (Q - n m m^T) / (n - 1)
```

调用 `covariance(0)` 可得到总体协方差。最终输出会执行对称化、最小特征值稳定、`P C P` 零和投影（`P = I - J/D`），并由非对角元重建对角元，使行列和在浮点误差范围内为零。

成分中心由平均 CLR 的稳定 softmax 给出：

```text
c_i = exp(m_i - max(m)) / Σ_k exp(m_k - max(m))
```

最后把舍入残差加到最大分量，保证 `sum(c) ≈ 1` 且所有有效单纯形域中的中心分量为正。

D×D 成分距离定义为：

```text
d_ij = sqrt(max(0, C_ii + C_jj - 2 C_ij))
```

它是 CLR 分量剖面在二阶矩空间中的欧氏距离，因此满足非负、对角为零、对称和三角不等式。对任意一组完整成分或组中心，`aitchisonDistanceMatrix()` 使用：

```text
d_A(p, q) = || CLR(p) - CLR(q) ||_2
```

## 快速开始

```cpp
#include "gsb/composition_stream.hpp"

using namespace gsb::composition;

int main() {
  constexpr std::size_t D = 64;
  CompositionStream stream(D);

  std::vector<double> rows(2'000'000 * D);
  // 填充严格正的行主序数据……

  Status status = stream.addBatch(rows.data(), 2'000'000);
  if (status != Status::Ok) {
    throw CompositionError(status);
  }

  std::vector<double> center = stream.center();
  std::vector<double> covariance = stream.covariance(1);
  std::vector<double> componentDistance = stream.componentDistanceMatrix(1);

  std::string state = stream.serialize();
  CompositionStream restored = CompositionStream::deserialize(state);

  CompositionStream shard(D);
  // 每个分片独立 addBatch 后……
  Status merged = stream.merge(shard);
  if (merged != Status::Ok) {
    throw CompositionError(merged);
  }
}
```

所有矩阵均为行主序，`matrix[i * D + j]` 表示第 `i` 行第 `j` 列。

也可以直接添加单条 `std::vector<double>`：

```cpp
std::vector<double> sample(D);
stream.add(sample);                 // 返回 Status
stream.addOrThrow(sample.data());   // 失败时抛 CompositionError
```

## 分片拓扑与序列化

每个分片可独立创建 `CompositionStream`、累计和序列化。协调端可以：

1. 反序列化所有分片状态；
2. 按任意顺序调用 `merge`；
3. 对合并后的状态输出中心、协方差和距离；
4. 保留各分片中心并调用 `groupCenterDistanceMatrix(shardStreams)` 输出组间 Aitchison 距离矩阵。

二进制格式包含魔数、版本、维度、计数、校验和以及完整 D×D 状态。反序列化会严格检查长度、维度、有限值和 FNV-1a 校验和；损坏输入返回 `CorruptState` 或 `ChecksumMismatch`，不会抛出未处理异常。

## 错误语义

| `Status` | 含义 |
| --- | --- |
| `InvalidDimension` | 维度为 0 或大于 128 |
| `NullData` | 数据指针为空 |
| `DimensionMismatch` | 向量或合并流维度不一致 |
| `NonFinite` | 输入包含 NaN 或无穷 |
| `NonPositive` | 输入包含零或负数 |
| `EmptyState` | 对空流请求输出 |
| `CountOverflow` | 样本计数溢出 |
| `CorruptState` / `UnsupportedVersion` / `ChecksumMismatch` | 序列化状态无效 |

`addBatch` 在修改聚合状态前完成整行校验和变换；遇到错误时当前行不会写入统计量。

## 构建与测试

使用 CMake：

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

直接编译测试也可以：

```bash
clang++ -std=c++17 -O2 -Wall -Wextra -Wpedantic \
  -Iinclude tests/test_composition_stream.cpp \
  -o /path/to/test_composition_stream
```

测试覆盖：

- 非正、NaN、无穷、空指针和维度错误；
- `1e6`、`1e-60`、`1e-300`、`1e300` 等整行缩放不变性；
- 16/24/128 维以及 12/18 个数量级跨度；
- 中心正单纯形、协方差对称、行列和、特征值非负和距离三角不等式；
- 分量置换后的行列精确对应；
- 顺序分片、逆序、平衡树合并、序列化分片合并；
- 与独立双精度两遍参考实现的 `1e-10` 相对误差；
- 序列化往返、确定性字节一致性和损坏状态；
- ASan + UBSan 构建通过。

## 性能基准

```bash
./build/bench_composition_stream --quick
./build/bench_composition_stream
```

基准生成 `2,000,000 × 64` 个双精度输入（约 977 MiB），计时只包含 `addBatch`，并额外输出最终化时间、状态内存和校验和。模块状态本身约 33 KiB；D=128 时状态约 131 KiB，满足内存随 `D^2` 增长。

在当前 Apple Silicon 共享主机上，使用 CMake 的 `-O3 -ffast-math` 构建多次运行时，`addBatch` 的用户态 CPU 时间最佳约 `1.08 s`，多数运行约 `1.10–1.12 s`；加 `-march=native` 的手工构建最佳约 `1.10 s`。该机器同时运行大量负载（load average 数百），墙钟会被调度和频率波动放大；在独占单核环境中，墙钟应与这些 CPU 时间接近。

## 文件

- `include/gsb/composition_stream.hpp`：可嵌入的单头模块。
- `tests/test_composition_stream.cpp`：无第三方框架的不变量和回归测试。
- `bench/bench_composition_stream.cpp`：百万级高维性能基准。
- `CMakeLists.txt`：头文件接口目标、CTest 和基准目标。
