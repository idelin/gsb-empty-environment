# MoE Expert-Parallel Routing Library

零外部依赖的 C++17 MoE 路由、Expert Parallel `AllToAll` 分发/归约与反向传播实现。
核心为 header-only，同时提供 `moe` 静态库目标供传统构建系统链接。

## 功能

- 确定性 Top-K 门控：按 logit 降序，完全相等时按较小 `expert_id` 决胜。
- `K >= 1`；支持全 logits Softmax（`SoftmaxMode::BeforeTopK`）与仅对 Top-K 概率重新归一化（`SoftmaxMode::AfterTopK`）。
- `group_limited_greedy`：专家按 EP Rank 分组，每个 token 最多进入 `max_groups_per_token` 个节点。
- `FixedCapacity`：`capacity = ceil(capacity_factor * T * K / E)`，逐专家截断溢出路由；被丢弃路由不进入专家计算，Combine 输出贡献 0。
- `Dropless`：精确变长重排，生成 `send_counts`、`recv_counts`、`send_displs`、`recv_displs`、目标 Rank 内按本地专家排序的紧凑缓冲区。
- 多 Rank 内存态 `AllToAll` Dispatch / Combine，以及沿同一置换表反向散射并累加梯度。
- 本地仿射专家库或自定义前向/反向回调。
- Switch/GShard 风格 `aux_loss = E * sum_i(f_i * P_i)`，并提供对路由概率与 logits 的解析梯度。
- 与单机朴素实现逐元素对比：`EpMoE::compare_with_reference`、`all_close`、`max_abs_difference`。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

所有库与测试源码以以下选项编译：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

CMake 目标：

- `moe::moe`：静态库接口，公开 include 路径。
- `moe::header_only`：仅头文件接口。

安装后可 `#include <moe/moe.hpp>`，也可使用兼容入口 `<moe.hpp>`、`<moe.h>` 或
`<moe/routing.hpp>`、`<moe/dispatch.hpp>`、`<moe/all_to_all.hpp>`、
`<moe/expert.hpp>`、`<moe/engine.hpp>`。

## 最小示例

```cpp
#include <moe/moe.hpp>

moe::RouterConfig config;
config.num_experts = 8;
config.top_k = 2;
config.num_ranks = 2;
config.experts_per_rank = 4;
config.routing_mode = moe::RoutingMode::GroupLimitedGreedy;
config.max_groups_per_token = 1;
config.softmax_mode = moe::SoftmaxMode::AfterTopK;
config.dispatch_mode = moe::DispatchMode::Dropless;

const std::size_t hidden = 16;
moe::EpMoE engine(config, hidden);
moe::AffineExpertBank experts(config.num_ranks,
                              config.experts_per_rank,
                              hidden);
experts.initialize_random(123U);

// 每个 Rank 的 token 数可以不同。
std::vector<std::vector<double>> hidden_states = {
    std::vector<double>(3 * hidden, 0.1),
    std::vector<double>(2 * hidden, -0.2)
};
std::vector<std::vector<double>> router_logits = {
    std::vector<double>(3 * config.num_experts, 0.0),
    std::vector<double>(2 * config.num_experts, 0.0)
};

moe::ForwardResult forward =
    engine.forward(hidden_states, router_logits, experts);

std::vector<std::vector<double>> output_grads;
for (const std::vector<double>& output : forward.outputs) {
    output_grads.push_back(std::vector<double>(output.size(), 1.0));
}
moe::BackwardResult backward =
    engine.backward(forward, output_grads, experts);

moe::ComparisonResult check =
    engine.compare_with_reference(hidden_states, router_logits, experts);
```

路由 logits 的形状必须为每 Rank `[T_r, E]`，token 隐状态为 `[T_r, H]`；
二者不需要相同维度。

## 关键语义

### 路由与归一化

- `expert_id / experts_per_rank` 是目标 EP Rank，本地专家编号为
  `expert_id % experts_per_rank`。
- 分组分数是该节点内最大的 `min(top_k, experts_per_rank)` 个 logit 之和。
  分组分数相同时选择较小 Rank；选定节点后再按全局 logit 降序选 Top-K。
- `RoutingResult::probabilities` 始终保存全体专家的 Softmax 概率，供辅助损失使用。
  `AfterTopK` 仅把选中专家的 `weights` 重新归一化到 1。
- `RoutingResult::expert_ids`、`weights`、`accepted` 均按 token-major、
  slot-major 排列。

### 容量

- 独立调用 `route_topk(logits, T, config)` 时，容量默认按该调用传入的 `T` 计算。
- 多 Rank `EpMoE` 默认把所有 Rank 的 token 总数作为公式中的 `T`，并在全局范围逐专家
  分配容量，因此目标专家的接收路由总数不会超过容量。
- 如需显式覆盖公式中的 token 数，可设置 `RouterConfig::capacity_num_tokens`。
- 容量按路由槽位截断：一个 token 的部分路由可被丢弃，其他被接受路由仍正常计算；
  所有路由都被丢弃的 token 在 Combine 输出中为零向量。
- `apply_global_capacity` 可对一组已独立计算的路由结果执行同样的全局容量分配。

### AllToAll 元数据

`RankAllToAllState` 中：

- `send_counts[t]` 是本 Rank 发往目标 Rank `t` 的已接受路由数。
- `recv_counts[s]` 是从源 Rank `s` 收到的路由数，满足
  `recv_counts[s] == source.send_counts[this_rank]`。
- `send_displs`、`recv_displs` 是路由槽位偏移，不是标量元素偏移；缓冲区为
  `[route_count, hidden_size]` 行主序。
- `expert_routes` / `expert_buffer` 按本地专家编号排序；同一专家内按源 Rank、
  原始 token、slot 稳定决胜。
- `expert_to_recv` 与 `recv_to_expert` 是互逆置换。
- `expert_offsets[e]..expert_offsets[e+1]` 定位本地专家 `e` 的紧凑行范围。

### 反向传播

Combine 为 `y_t = sum_j w_tj * f(x_t)`。反向过程：

- 以 `dL/dy_t` 和保存的专家输出计算 `dL/dw_tj`。
- 将 `w_tj * dL/dy_t` 经反向 `AllToAll` 送回目标 Rank 的本地专家。
- 专家反向产生输入梯度与参数梯度，再沿原置换散射并累加回各源 Rank 的原始 token。
- 门控反向分别处理全 Softmax 与 Top-K 重归一化 Softmax 的 Jacobian。
- 默认 `aux_loss_coeff = 0.0`；设置非零后，`backward` 会把辅助损失梯度加入
  `logit_grads`。原始辅助梯度单独保存在 `aux_logit_grads`。

`switch_aux_loss(routing, use_accepted_counts)` 的计数默认来自容量截断前的 Top-K
选择；传 `true` 可改为实际被接受的路由。辅助损失对各 Rank 局部损失取平均。

### 专家执行器

- `AffineExpertBank`：内置 `y = W x + b`，反向返回 `dx`、`dW`、`db`。
- `CallbackExpertExecutor`：注入自定义前向与反向仿射回调，不要求外部依赖。

自定义执行器需实现 `moe::ExpertExecutor` 的 `forward` 与 `backward`。

## 文件

- `include/moe/moe.hpp`：完整 header-only 实现。
- `src/moe.cpp`：静态库锚点。
- `tests/test_moe.cpp`：确定性路由、容量、变长多 Rank、分组限流、正反向
  AllToAll、辅助损失与有限差分测试。
