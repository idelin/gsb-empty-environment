# `w11_df208c5128` — 零依赖流式转移熵库

面向多变量因果发现服务的 Rust 2021 库，用于在两路有序离散序列 `X -> Y`
之间增量统计转移熵（Transfer Entropy, TE），并支持时间连续分片的精确合并。

## 统计口径

设 `k = y_history`、`l = x_history`。按时间顺序推入配对样本 `(x_t, y_t)`，
在到达目标时刻 `n` 时统计：

```text
TE(X -> Y; k, l)
  = I(Y_n ; X_{n-1}, ..., X_{n-l} | Y_{n-1}, ..., Y_{n-k})
  = Σ p(b, u, v) log [ p(b | u, v) / p(b | u) ]
```

其中：

- `b = Y_n` 是当前目标值；
- `u = (Y_{n-1}, ..., Y_{n-k})` 是目的序列历史上下文；
- `v = (X_{n-1}, ..., X_{n-l})` 是源序列历史上下文。

库内维护四张一致的整数计数表：

- `J(b,u,v)`：联合转移单元格；
- `Y(b,u)`：给定 Y 历史和目标值的计数；
- `C(u,v)`：Y/X 历史上下文计数；
- `U(u)`：Y 历史上下文计数。

因此 TE 直接由同一组经验联合计数计算，不使用近似窗口、随机置换或外部依赖。

## 快速使用

```rust
use w11_df208c5128::TransferEntropy;

let mut te = TransferEntropy::<u64>::new(1, 1)?;

for (x, y) in series.iter().copied() {
    te.push(x, y);
}

println!("TE = {:.9} nats, {:.9} bits", te.te_nats(), te.te_bits());
assert!(te.te_nats() >= 0.0);
```

`Config::nats(k, l)`、`Config::bits(k, l)` 和
`Config::with_log_base(k, l, base)` 可选择对数单位。`T` 只需实现
`Copy + Eq + Hash`，因此 `u8/u16/u32/u64/usize/i32/i64`、枚举和小型元组
都可作为离散符号。

需要样本权重时使用整数权重：

```rust
te.push_weighted(x, y, 3);
```

将所有正权重整体乘以同一个正整数不会改变归一化经验分布，因此 TE 保持不变。

## 时间连续分片合并

每个分片只处理自己的不相交时间切片。独立分片会丢失切片开头最多
`max(k, l)` 个目标对应的跨片滞后项；`merge_contiguous` 会从左片保留的
尾部窗口和右片保留的头部窗口重建这些转移，再合并计数表：

```rust
use w11_df208c5128::{merge_shards, TransferEntropy};

let shards: Vec<TransferEntropy<u64>> = chunks
    .iter()
    .map(|chunk| {
        let mut shard = TransferEntropy::<u64>::new(2, 2).unwrap();
        shard.push_slice(chunk);
        shard
    })
    .collect();

let merged = merge_shards(shards)?;
assert!((merged.te_nats() - one_pass.te_nats()).abs() < 1e-10);
```

也可以逐个合并：

```rust
let mut merged = TransferEntropy::<u64>::new(2, 2)?;
for chunk in &chunks {
    let mut shard = TransferEntropy::<u64>::new(2, 2)?;
    shard.push_slice(chunk);
    merged.merge_contiguous(&shard)?;
}
```

合并要求所有分片的 `(y_history, x_history)` 相同，并且分片按时间先后、
互不重叠。若宿主已经把前片尾部作为 overlap 喂给右片，则应直接使用一个
持续累积的 `TransferEntropy`，不要再叠加自动边界修复。

## 需求保障

- **非负**：TE 是同一经验联合分布上的条件互信息；使用 Kahan 求和降低
  抵消误差，并对最终浮点噪声执行 `max(0.0)`。
- **独立收敛**：插件估计量是一致估计；固定历史和有限离散字母表下，
  独立过程的 TE 随样本量收敛到零。测试覆盖 100k 个二值独立样本和
  `(k,l)=(2,2)` 的 60k 样本。
- **有限样本偏差诊断**：`report().miller_madow_bias_nats` 与
  `te_bias_corrected()` 提供占用单元格参数差形式的 Miller–Madow 修正；
  主 `te()` 保持标准经验 TE 定义和权重缩放不变性。
- **权重整体缩放不变**：权重为整数计数/复制权重；所有计数按同一正整数
  缩放后，概率比值和 TE 不变。集成测试断言多个缩放因子下结果逐位一致。
- **常数退化**：常数序列只有一个单元格，所有条件概率比为 1，TE 为精确
  零；空序列、样本不足和零权重路径均安全返回零。
- **性能**：热路径使用紧凑上下文 ID、确定性 Fx 哈希表、环形历史和内联
  计数更新；新上下文才分配。千万级样本吞吐示例：

  ```bash
  cargo run --release --example bench_10m
  ```

## 验证

```bash
cargo test
cargo test --release
cargo run --release --example bench_10m
```

集成测试位于 `tests/transfer_entropy.rs`，覆盖常数退化、空输入、独立零偏差
收拢、延迟因果信号、权重缩放、多种切分点的分片等价性、加权分片合并、
配置不匹配和对数单位。

## 模块结构

- `src/config.rs`：历史长度与对数单位配置。
- `src/ring.rs`：固定容量 chronological 历史环。
- `src/intern.rs`：变长历史模式到紧凑 ID 的 Interner。
- `src/hash.rs`：零依赖确定性 Fx `Hasher`。
- `src/estimator.rs`：计数表、TE 求值、偏差诊断和连续分片合并。
- `tests/transfer_entropy.rs`：行为与回归测试。
- `examples/bench_10m.rs`：千万样本单核吞吐示例。

本 crate 不依赖任何 crates.io 包，也不使用 `unsafe`。
