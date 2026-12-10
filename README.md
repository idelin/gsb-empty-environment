# w11_697552d4e9

零外部依赖的 Rust 流式带权广义均值库，面向比率跨度达到 `1e-150..=1e150`、
分片乱序合并和异常样本诊断的分布式吞吐/延迟倍率聚合场景。

## 能力

- 增量写入 `(value, weight)`，状态为常数个 `f64`/计数器，内存不随样本数增长。
- 同时计算加权算术均值、几何均值和调和均值。
- 使用二进制指数缩放矩求和，避免直接连乘导致的上溢为无穷、下溢为零。
- 每个分片是同一个 `GeneralMean`，可按任意二叉树顺序 `merge`。
- 对 `NaN`、无穷、负值、负权重、零权重、零值提供结构化诊断和可配置策略。
- 输出前执行 `H <= G <= A` 顺序投影，消除最后 1–2 ULP 的浮点反转。
- 纯 Rust `std`，无第三方依赖，`edition = "2021"`。

## 快速开始

```toml
[dependencies]
w11_697552d4e9 = { path = "." }
```

```rust
use w11_697552d4e9::{GeneralMean, ZeroPolicy};

let mut stats = GeneralMean::new();
stats.add(2.0, 1.0).unwrap();
stats.add(4.0, 3.0).unwrap();

let means = stats.means()?;
println!("A={}", means.arithmetic); // 3.5
println!("G={}", means.geometric); // 3.363585661014858
println!("H={}", means.harmonic); // 3.2

assert!(means.harmonic <= means.geometric);
assert!(means.geometric <= means.arithmetic);
```

零值默认采用 `ZeroPolicy::Propagate`：若存在正权重零样本，则数学上
`G = H = 0`，并记录 `DiagnosticKind::ZeroValue` 警告。也可以选择
`Ignore` 完全跳过零值，或 `Reject` 让 `add` 返回 `MeanError::ZeroValueRejected`。

## 分片合并

```rust
use w11_697552d4e9::GeneralMean;

let shards: Vec<GeneralMean> = partitioned_samples
    .into_iter()
    .map(|samples| GeneralMean::from_weighted(samples).unwrap())
    .collect();

let mut merged = GeneralMean::new();
for shard in &shards {
    merged.merge(shard); // 可按任意二叉树顺序调用
}

let means = merged.means().unwrap();
```

`GeneralMean` 还实现了 `AddAssign<&GeneralMean>`、`Add<&GeneralMean>` 和
`Extend<Sample>`。诊断计数器和固定容量最近记录环会随合并一起聚合。

## 数值方法

定义：

- `W = Σ wᵢ`
- `A = Σ wᵢxᵢ / W`
- `G = exp(Σ wᵢ ln xᵢ / W)`
- `H = W / Σ(wᵢ / xᵢ)`

库不维护原始乘积，而是把每个和表示为 `mantissa * 2^exponent`。权重与样本的
二进制尾数、指数直接分解后相乘/相除，再以公共指数对齐求和；最终比值才还原为
`f64`。因此 `1e-150` 与 `1e150` 同时出现时不会发生连乘溢出或下溢归零。

齐次性由矩定义保证：所有 `xᵢ` 乘以 `c > 0` 后，`A/G/H` 均按 `c` 缩放；
所有权重乘以同一正因子后，所有比值中的 `W` 与加权矩同步缩放。对 2 的幂权重
缩放，当前实现可得到位级一致的结果。

## 诊断

```rust
let diagnostics = stats.diagnostics();
for diagnostic in diagnostics.recent() {
    println!("{} @{}: {}", diagnostic.code, diagnostic.index, diagnostic.message);
}

let invalid_count =
    diagnostics.count(w11_697552d4e9::DiagnosticKind::InvalidSample);
```

诊断日志只保留最近 16 条记录，同时维护按类别计数，避免千万级坏样本导致无界内存。

## 验证与性能

```bash
cargo test
cargo test --release
cargo run --release --example throughput -- 10000000
```

内置测试覆盖已知加权均值、`1e-150..=1e150` 极端跨度、缩放齐次性、权重缩放不变性、
七种分片与平衡树合并顺序、零值/零权重/非法输入和诊断计数。性能示例输出单核吞吐、
每样本纳秒数及最终顺序不变量。
