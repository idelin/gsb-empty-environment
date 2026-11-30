# Zero-Bubble Pipeline Scheduler

零外部依赖的 C++17 头文件库，用于对流水线并行训练调度器建模、生成调度表，
并用同步点对点通信事件仿真器检查死锁、Makespan、气泡率与每阶段峰值激活显存。

## 能力

- 建模 `P` 个物理流水线阶段、`M` 个微批、`V >= 1` 个虚拟流水线阶段。
- 每个物理阶段可独立配置 `(t_F, t_B, t_W)`、激活显存上限与统一 P2P 延迟。
- 提供 `1F1B`、`Interleaved-1F1B`、`Zero-Bubble` 三类可切换生成器。
- Zero-Bubble 将反向拆为 `B`（输入梯度）与 `W`（权重梯度），支持 `ZB-H1`、
  `ZB-H2`；`ZB-H2` 同时评估提前回收候选与平衡候选，不会因提前回收劣化 Makespan。
- 内置同步 `Send`/`Recv` 配对事件仿真器，可定位双向 Send、双向 Recv 或混合
  等待形成的通信环路。
- 校验全部偏序、阶段内计算串行、显存上限、通信配对与死锁，并输出端到端指标。

## 构建与测试

```bash
cmake -S . -B /path/to/build
cmake --build /path/to/build
ctest --test-dir /path/to/build --output-on-failure
```

测试目标以 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译。库本身为
`include/zero_bubble_scheduler.hpp` 单头文件，无外部依赖。

## 快速使用

```cpp
#include "zero_bubble_scheduler.hpp"

zbs::PipelineConfig config;
config.physical_stages = 4;
config.microbatches = 8;
config.virtual_stages = 1;
config.p2p_latency = 0.2;
config.stages.resize(4);
for (std::size_t rank = 0; rank < config.stages.size(); ++rank) {
    config.stages[rank].forward_time = 1.0;
    config.stages[rank].backward_input_time = 0.8;
    config.stages[rank].backward_weight_time = 0.5;
    config.stages[rank].memory_limit = 4.0;
}

zbs::Scheduler scheduler(config);
zbs::Schedule schedule =
    scheduler.generate_zero_bubble(zbs::ZeroBubbleVariant::H2);
zbs::Evaluation evaluation = zbs::ScheduleValidator::evaluate(schedule);

// schedule.metrics: Makespan、bubble_ratio、每 rank 峰值显存、W 填泡计数
// evaluation: 偏序/串行/显存/死锁校验及错误列表
```

验证 Zero-Bubble 相对同一配置的 1F1B 家族严格降低气泡率：

```cpp
zbs::ZeroBubbleComparison result =
    zbs::ScheduleComparison::verify_zero_bubble_advantage(
        config, zbs::ZeroBubbleVariant::H2);
// result.requirement_satisfied 覆盖 M >= 2*P、全部校验与严格改善
```

## 调度语义

逻辑阶段按 `logical = chunk * P + rank` 映射到物理阶段；`V > 1` 时每个物理
阶段持有 `V` 个虚拟阶段。跨物理阶段依赖带有 `p2p_latency`，阶段内依赖为零延迟。

Zero-Bubble 强制以下依赖：

- `F(s,m) -> F(s+1,m)`
- `F(last,m) -> B(last,m)` 以及 `F(s,m) -> B(s,m)`
- `B(s,m) -> B(s-1,m)`
- `B(s,m) -> W(s,m)`

生成器优先派发就绪的 `F`/`B`，并按关键路径长度打破同微批候选的平局。阶段等待
通信或显存受限时，就绪 `W` 会填入气泡；`ZB-H2` 还会在显存高水位时尝试提前回收
安全 `W`。

显存模型：`F` 分配一份激活；`B` 结束时把该激活压缩为 `residual_memory`；
`W` 结束时完全释放残余。`residual_memory` 默认 `0.25`，可按配置调整。同一物理
阶段的虚拟阶段共享 `memory_limit`。

## 指标定义

- `makespan`：全部计算与通信依赖完成的最晚时间。
- `bubble_ratio = 1 - (所有计算时长之和) / (P * makespan)`。
- `peak_memory[rank]`：该物理阶段所有在途激活与残留显存的峰值。
- `weight_bubble_fills`：`W` 填入否则会空闲的气泡槽次数。
- `early_memory_reclaims`：因 `F` 显存受阻或 `ZB-H2` 高水位策略而提前执行 `W`
  的次数。

同步 P2P 仿真器按每 rank 的通信流顺序执行阻塞式 `Send`/`Recv`；两端都到达后
才推进，转移耗时 `p2p_latency`。若所有未完成 rank 都在等待且无在途转移，则报告
死锁环路、涉及 rank 与 transfer id。
