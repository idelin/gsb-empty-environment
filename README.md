为大规模模型训练框架实现可导入的 Go 流水线并行微批次（Micro-batch）执行计划生成器与同步状态机包（零外部依赖），支持 GPipe、标准 1F1B（One-Forward-One-Backward）以及交错式 1F1B（Interleaved 1F1B，每个 Rank 持有 V 个虚拟阶段）三种调度策略。输入包括流水线阶段数 P、每 Rank 虚拟块数 V、微批次数 M（须校验 M >= P 或合理处理边界错误）以及各阶段激活显存占用；生成器为每个 Rank 输出精确的有序动作序列（Forward(mb, v)、Backward(mb, v)、SendForward/RecvForward、SendBackward/RecvBackward）。核心约束包括：跨 Rank 的所有 Send/Recv 必须严格一一匹配且无循环等待死锁（如按奇偶 Rank 错开收发顺序）、任意微批次的 Backward 必须严格晚于其在所有更深阶段的 Forward 与 Backward 依赖、且 1F1B 稳态下每个 Rank 同时在途的未释放激活张量数严格不超过理论上限。提供内置离散事件执行验证器，通过全组合参数 (P, V, M) 仿真验证零死锁、精确依赖序与气泡率公式一致性。

## 实现：`pipeline` 包

零第三方依赖，入口为 `pipeline.GeneratePlan(cfg)`，返回的 `*pipeline.Plan` 同时携带每
个 Rank 的有序动作序列、理论在途激活上限与权威离散时间戳。

- `pipeline/types.go`：`Config`、`Plan`、`Action`、策略与动作枚举、参数校验（`M >= P`、
  `V` 与策略匹配、激活显存长度与非负）、makespan/气泡率公式。
- `pipeline/schedule.go`：GPipe 模板与统一的依赖驱动离散事件构造器（标准 1F1B 与交错式
  1F1B）。采用 Megatron 风格的交错（strided）虚拟阶段映射，全局阶段 `g = v*P + r` 由
  Rank `r` 的第 `v` 块持有；每个时间步每个 Rank 至多执行一个计算动作，跨 Rank 输出仅在
  下一步可见（阻塞 rendezvous 语义），从构造上杜绝同步循环依赖。
- `pipeline/channel.go`：在计算动作间插入 `Send/Recv` rendezvous。通道按全局阶段边界命名，
  含每个微批次的局部序号以消歧；偶数 Rank 先发后收、奇数 Rank 先收后发，保证任意相连
  Rank 对中恰有一端先阻塞在 Recv，无 send/send 循环等待死锁。
- `pipeline/simulator.go`：两套验证器。`Validate()` 是无时钟阻塞 rendezvous 状态机，校验
  Send/Recv 严格一一匹配、零死锁、happens-before 依赖序与在途激活/显存上限；`Simulate()`
  基于生成器权威时间戳做带时钟离散事件回放，输出 makespan、气泡空闲步、实测气泡率与每
  Rank 峰值显存。

### 理论上限

- GPipe 每 Rank 峰值在途激活：`M*V`。
- 标准 1F1B：`P-r`（Rank `r`）。
- 交错式 1F1B：`P*V-r`。

穷举测试 `TestExhaustive` 覆盖 `P=1..5`、`V=1..3`、`M=P..7` 的全部合法组合，断言零死锁、
精确依赖序、在途激活不越界，以及仿真 makespan 与生成器权威值、气泡率恒等式完全一致。
