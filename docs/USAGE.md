# 流式加权尾部风险模块

`include/tail_risk/tail_risk.hpp` 是仅依赖 C++17 标准库的 header-only 模块，命名空间为 `tail_risk`。它面向千万级带权损失/延迟样本，提供固定内存的加权分位数、条件尾部期望（CTE/ES）、增量与批量更新、任意层级合并、版本化二进制序列化和确定性错误码。

## 构建与验证

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure

./build/tail_risk_bench --n=10000000 --cap=65536
./build/tail_risk_bench --n=2000000 --cap=65536 --shards=8
```

也可以直接编译：

```sh
clang++ -std=c++17 -O3 -march=native -Iinclude \
  tests/tail_risk_test.cpp -o tail_risk_test
./tail_risk_test
```

## 快速集成

```cpp
#include "tail_risk/tail_risk.hpp"

using namespace tail_risk;

TailRiskSketch risk;  // 默认 65536 个自适应网格段 + 16384 条精确极端归档

Status single = risk.update(123.456, 1.0);
if (!single.ok()) {
    // single.code() 为确定性 ErrorCode，single.error().message 为稳定文本
}

std::vector<double> values = { /* ... */ };
std::vector<double> weights = { /* ... */ };
Status batch = risk.update_batch(values.data(), weights.data(), values.size());
risk.flush();  // 可选：立即把暂存批压缩进固定状态

Result<TailRiskEstimate> tail = risk.tail_risk(0.9999);
if (tail.ok()) {
    const double q9999 = tail.value().quantile;
    const double cte9999 = tail.value().conditional_tail_expectation;
}

TailRiskSketch shard_a;
TailRiskSketch shard_b;
risk.merge(shard_a);  // 可反复合并，支持树形/任意层级拓扑
risk.merge(shard_b);

std::vector<std::uint8_t> blob = risk.serialize();
Result<TailRiskSketch> restored = TailRiskSketch::deserialize(blob);
```

批量接口也接受 `std::vector<double>` 的值/权重数组，或 `std::vector<WeightedSample>`。单条接口为 `update(double value, double weight = 1.0)`，并提供 `add` 别名。

## 错误契约

所有校验不通过时返回 `Status` 或 `Result<T>`，不以异常表达输入错误：

- `ErrorCode::NonFiniteValue`：值为 NaN 或无穷。
- `ErrorCode::InvalidWeight`：权重非有限、为零或负数。
- `ErrorCode::InvalidConfidence`：置信水平不是有限值或不在 `(0, 1)`。
- `ErrorCode::InvalidArgument`：空指针、长度不一致、容量或仿射系数非法。
- `ErrorCode::EmptyState`：空状态查询尾部指标。
- `ErrorCode::InvalidSerialization`：魔数、版本、边界、长度或 FNV-1a 校验和错误。

批量更新会先完整校验数组，再进入内部定长暂存路径；非法输入不会产生半批状态。

## 数值与内存设计

- 权重使用 `mantissa + 二进制指数` 的 `Weight` 表示和指数对齐加法，覆盖题目给出的 `10^-120` 到 `10^120` 及全局 `2^k` 缩放，避免直接累计时的下溢、溢出和尺度相关漂移。
- 主摘要为固定容量的尾部加密秩网格：默认 65536 个有序段，边界使用 `tanh` 映射向两端加密；每段保存端点和由底层曲线积分得到的条件均值。
- 额外维护最多 16384 条最高值精确归档。默认参数下，千万级等权/常规权重样本的 `0.999` 与 `0.9999` 尾部由归档精确路径计算；分片合并时归档按 Top-K 归并，因此不同分片拓扑得到相同极端尾部结果。
- 暂存批默认最多积累 262144 条记录，并使用纯标准库实现的 16 位基数排序和线性归并；压缩、合并和查询均不按样本数增长容器。默认状态在 Apple Clang/arm64 下实测常驻约 15.6 MB（约 14.9 MiB，包含网格、归档、暂存和排序工作区），与样本总数无关。
- CTE 通过“相对分位点的非负尾部偏差加权积分”计算，并在浮点 rounding 后再次保证 `CTE >= quantile`，不会出现十亿级平移后 CTE 低于分位点的单调性破坏。
- 排序、秩分组和网格映射只依赖顺序与权重，对正缩放和平移保持仿射一致；另提供 `apply_affine(scale, shift)` 对已落盘/已合并状态直接做正缩放和平移。
- 序列化格式带 `TRSK` 魔数、版本号、显式小端编码和 FNV-1a 校验和；反序列化严格检查边界、有限值、正权重和记录数。

## 已覆盖的验证

`tests/tail_risk_test.cpp` 由 CTest 注册，覆盖：

- 五类结构化错误和损坏序列化；
- 小样本全归档下多个置信水平与全量排序基准一致；
- `1e9` 平移、`2.5` 正缩放和状态级仿射的同量/一次齐次关系；
- 单条与批量更新的序列化字节一致；
- 序列化往返和校验和失败；
- 正态、指数、Pareto 重尾、带权数据的 8 分片顺序合并与树形合并；
- `10^-120..10^120` 权重、`2^±400` 全局权重缩放和固定内存上界。

精度探针矩阵中，默认参数对 `0.999`/`0.9999` 的分片合并结果与全量最近秩基准达到约 `1e-15` 相对误差；正式测试对通用分布保留 `1e-4` 硬性阈值。`bench/tail_risk_bench.cpp` 输出更新秒数、吞吐、常驻字节、网格段数和两个尾部指标。

在当前 Apple Clang 21 / arm64 的 Release 构建中，`tail_risk_bench --n=10000000 --cap=65536` 将 `update_batch` 与最终 `flush` 一并计时，多次运行约为 `0.69–0.76` 秒；`--shards=8` 的合并结果与单状态全量结果一致。
