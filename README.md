超大规模 Transformer 训练常采用 Megatron-LM 交错式流水线并行（Interleaved 1F1B），将 `P` 个物理流水线阶段（Stage `0..P-1`）上的每张卡分配 `V` 个不连续虚拟模型块（Virtual Pipeline Stage `0..V-1`），从而把流水线气泡率（Bubble Fraction）从 `(P-1)/M` 缩小 `V` 倍！但交错式 1F1B 的通信配对与显存生命周期远比普通 1F1B 复杂：微批次（Microbatch `0..M-1`）需按每组 `P` 个（当 `M` 为 `P` 整数倍时，或支持非整倍边界）在虚拟块之间循环交错推进，每个物理 Stage 须精确计算自身的 Warmup 前向步数 `num_warmup = min(total_microbatches, (P - rank - 1) * 2 + (V - 1) * P)`、稳态 1F1B 交替步数与 Cooldown 反向步数；任何一对相邻物理 Stage 之间的 `SendForward`/`RecvForward` 与 `SendBackward`/`RecvBackward` 若顺序错配或奇偶 Rank 收发方向未错开就会立刻产生分布式点对点通信死锁！同时，在开启激活重计算（Activation Checkpointing）与异步跨边界通信重叠下，需精确追踪每个 Rank 的在途激活显存峰值与总气泡时长。为分布式训练运行时交付可导入的零外部依赖 Go Interleaved 1F1B 调度规划与通信无死锁验证包。规则：1）给定 `(P, V, M)`、各虚拟块的前向/反向耗时与激活显存开销，为全部 `P` 个物理 Rank 生成完整的有序指令调度序列（`FWD(mb, v)`、`BWD(mb, v)`、`SEND_FWD`/`RECV_FWD`、`SEND_BWD`/`RECV_BWD`）；2）强制满足严格因果依赖：任意 `(mb, v)` 的前向必在 `(mb, v-1)`（跨环回绕 `rank P-1 -> 0` 时进入下一虚拟块！）完成且收到激活后执行；反向严格按前向逆序从 `(rank=P-1, v=V-1)` 回传至 `(rank=0, v=0)`；3）通过显式奇偶配对或非阻塞配对顺序杜绝全部 P2P 环路死锁，并提供内置离散事件多 Rank 仿真执行器验证所有 `P` 个 Rank 均能无死锁跑完全部 `M * V` 次前向与反向；4）精确计算每个 Rank 的最大并发常驻激活数（Peak In-Flight Activations，与理论公式核对）、端到端总耗时（Makespan）与实际流水线气泡率，并与非交错 1F1B（`V=1`）对比验证气泡缩减。验收覆盖 `(P=4, V=2, M=8)` 与 `(P=4, V=3, M=12)` 无死锁端到端仿真、跨物理环 `rank P-1 -> 0` 虚拟块衔接、全依赖因果序、精确峰值激活显存计算及气泡率显著低于 `V=1`。

## 交付说明（`pipeline` 包）

零外部依赖的 Go Interleaved 1F1B 调度规划与通信无死锁验证包，位于 `pipeline/`：

- `Generate(Config{P, V, M, FwdTime, BwdTime, ActMem, CommTime})` 为全部 `P` 个物理 Rank 生成有序指令流（`FWD`/`BWD`/`SEND_FWD`/`RECV_FWD`/`SEND_BWD`/`RECV_BWD`），Warmup 步数满足 `min(M*V, (P-rank-1)*2+(V-1)*P)`；M 非 P 整倍时按补齐网格生成后剔除补齐微批次，保证无死锁。
- `VerifyCausalOrder(s)` 静态校验：rank 内结构依赖、逐信道收发标签配对、基于 Lamport 时钟的全局因果序（含 `rank P-1 -> 0` 跨环虚拟块衔接，前向严格递增、反向严格递减）。
- `Simulate(s)` 内置离散事件多 Rank 执行器：非阻塞发送 + 阻塞接收，验证无死锁跑完全部 `M*V` 次前向/反向，输出 Makespan、各 Rank 气泡率、峰值在途激活数与显存。
- `Analyze(s)` 交叉核对解析峰值、仿真峰值与理论公式；`CompareBubble(cfg)` 与 V=1 非交错基线对比气泡率。

运行测试：`go test ./pipeline/`
