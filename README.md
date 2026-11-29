Megatron-LM 在千卡大模型训练中采用交错式 1F1B（Interleaved 1F1B）流水线并行：每个物理流水线阶段（`rank in [0, P-1]`）承载 `V` 个不连续的模型虚拟分块（Virtual Stage `v in [0, V-1]`，共 `P * V` 个逻辑层块），将 `M` 个微批次（要求 `M % P == 0`）按每组 `P` 个微批次轮转推进，把流水线气泡率从 `(P-1)/M` 骤降至 `(P-1)/(V*M)`！但交错式 1F1B 的调度时序比普通 1F1B 复杂得多，极易在三处引发集合死锁或显存爆掉：1）精确 Warmup / Steady 1F1B / Cooldown 步数计算：每个 Rank 的 Warmup 前向步数为 `min(total_microbatches, (P - rank - 1) * 2 + (V - 1) * P)`（严格按 Megatron 公式推导，确保各虚拟分块激活按时回流！），稳态阶段严格交替执行 `1 Forward + 1 Backward`，收尾阶段排空全部剩余 Backward；2）双向点对点通信防死锁配对：任意时刻某物理 Rank 可能既要向 `rank+1` 发送某虚拟分块的前向激活，又要从 `rank-1` 接收另一微批次的前向激活，同时在反向上与相邻 Rank 交换梯度，且首尾 Rank（`0` 与 `P-1`）需跨虚拟分块边界回环通信（`P-1` 的 `v` 块输出传给 `0` 的 `v+1` 块！）；所有 Rank 在同一逻辑时钟步的 `Send`/`Recv` 必须严格对称无环形等待死锁；3）激活显存峰值严格受限与梯度累积依赖：任一微批次 `m` 在虚拟块 `v` 的前向必须等其 `v-1` 块输出到达；反向必须等本微批次更高块 `v+1` 梯度到达，并在反向完成后立即释放对应前向激活内存，确保每个 Rank 同时在途的未释放激活数严格不超过理论峰值上限。为分布式训练调度引擎交付可导入的零外部依赖 Go Megatron-LM 交错式 1F1B 流水线编译与仿真包。规则：1）实现通用 `(P, V, M)` 交错式 1F1B 调度计划生成器（兼容 `V=1` 退化为标准 1F1B 及 `V >= 2` 交错模式），精确输出每 Rank 的操作与收发通信序列；2）实现全 Rank 并发/事件驱动通信仿真器，验证每条微批次前向严格按 `0 -> P*V-1`、反向严格按 `P*V-1 -> 0` 执行，无死锁、无消息错配、无激活泄漏；3）精确统计气泡率、各 Rank 峰值在途激活数及每虚拟分块完整梯度累积计数；4）提供单元测试覆盖 `(P=4, V=1, M=8)`、`(P=4, V=2, M=8)`、`(P=4, V=3, M=12)`、`(P=8, V=2, M=16)` 的零死锁执行、气泡率显著下降验证及激活峰值上界断言。

## 交付：`pipeline` 包（零外部依赖）

```go
import "prescreen.local/ps-635db202e7/pipeline"

s, _ := pipeline.Generate(4, 2, 8)          // 编译 (P, V, M) 交错式 1F1B 调度
fmt.Println(s)                              // 打印每 Rank 的操作与收发序列
res, _ := pipeline.Simulate(s, pipeline.DefaultSimOptions()) // 全 Rank 并发仿真 + 校验
fmt.Println(res.Makespan, res.BubbleRate, res.BubbleOverhead)
fmt.Println(res.Ranks[0].PeakInflight)      // 各 Rank 峰值在途激活数
```

- `Generate(P, V, M)`：按 Megatron 公式 `min(M*V, (P-rank-1)*2+(V-1)*P)` 计算 Warmup，稳态严格 1F1B，收尾排空反向；`V=1` 退化为标准 1F1B。
- `Simulate`：每 Rank 一个 goroutine，点对点信箱配对收发；校验微批次前向 `0 -> P*V-1` / 反向 `P*V-1 -> 0` 顺序、死锁（超时报告各 Rank 停滞点）、消息错配、激活泄漏与峰值上界 `min(warmup+1, M*V)`、每虚拟分块梯度累积数 `== M`。
- 仿真气泡开销 `BubbleOverhead` 与理论值 `(P-1)/(V*M)` 精确一致（见单元测试）。
- 测试：`go test ./pipeline/ -race -v`。
