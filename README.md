# Sparse MoE Routing

一个只依赖 CPU 版 PyTorch 的稀疏混合专家路由/调度实现。模块把**全局路由决策**与**副本内专家计算**分离：先用全局 Router 得分和全局 token id 生成不可变 `RoutingPlan`，任意副本切分、样本乱序或空副本都只执行同一份容量裁决。

## 安装与导入

```bash
pip install -e .
```

```python
from sparse_moe import (
    TopKRouter,
    build_routing_plan,
    route_and_dispatch,
    route_shards,
    combine_shard_outputs,
    load_balance_loss,
)

# 兼容导入
from moe_routing import SparseMoE
from sparse_routing import SparseMoELayer
```

包内主要入口：

- `TopKRouter` / `SparseRouter`：TopK 门控与容量计划。
- `build_routing_plan`：由全局得分与全局 token id 生成确定性计划。
- `route_and_dispatch`：单副本分发、专家调用、加权聚合和反传。
- `route_shards`：一次生成全局计划，再对多个副本应用该计划。
- `combine_shard_outputs`：按全局 token id 重排并拼接副本输出。
- `load_balance_loss` / `load_balance_stats`：可跨副本合并的 LoadBalance 辅损失。
- `SparseMoE` / `ExpertDispatch`：可训练层封装。

## 基本用法

```python
import torch
from sparse_moe import TopKRouter, route_and_dispatch, route_shards

num_tokens, num_experts, hidden = 8, 4, 16
router = TopKRouter(
    num_experts,
    top_k=2,
    capacity_factor=1.25,
    score_mode="logits",       # 或 "probs"
    weight_mode="topk_softmax",
)

hidden_states = torch.randn(num_tokens, hidden, requires_grad=True)
router_logits = torch.randn(num_tokens, num_experts, requires_grad=True)
token_ids = torch.arange(num_tokens)  # 全局唯一，允许乱序

experts = torch.nn.ModuleList([
    torch.nn.Linear(hidden, hidden) for _ in range(num_experts)
])

result = route_and_dispatch(
    hidden_states,
    router_logits,
    experts,
    router=router,
    token_ids=token_ids,
    overflow_mode="passthrough",
)
loss = result.output.sum() + result.aux_loss
loss.backward()
```

### 多副本一致路由

真随机切分时，不要在每个副本上分别用局部 token 数重新计算容量。先生成一次全局计划，再让所有副本应用它：

```python
global_logits = torch.cat(shard_logits, dim=0)
global_ids = torch.cat(shard_token_ids, dim=0)
plan = router.plan(global_logits, token_ids=global_ids)

shard_results, plan = route_shards(
    shard_hidden,
    shard_logits,
    shard_token_ids,
    experts,
    plan=plan,
    router=router,
)

merged = combine_shard_outputs(
    [result.output for result in shard_results],
    [result.token_ids for result in shard_results],
)
```

`route_shards` 的每个结果都携带同一个全局 `aux_loss`，聚合训练目标时只加一次；诊断用的局部值在 `local_aux_loss`。

## 确定性规则

1. **Token 规范化**：计划张量始终按全局 token id 升序存放，样本乱序不会改变计划。
2. **TopK 并列**：门控分数相等时选择较小的专家编号；实现使用 stable sort，不依赖 `torch.topk` 的未定义并列顺序。
3. **容量并列**：同一专家在容量边界上的分数相等时，选择较小的全局 token id。
4. **全局容量**：默认容量为

   ```text
   ceil(capacity_factor * global_num_tokens * top_k / num_experts)
   ```

   与副本数量、单副本 token 数无关；也可通过 `capacity=` 固定。
5. **辅损失**：`num_experts * sum_e(f_e * p_e)`，其中 `f_e` 为**容量截断前**的 TopK 路由占比，`p_e` 为全专家 softmax 概率的全局均值。空副本的统计分子与分母均为 0，可安全合并。
6. **输出聚合**：专家只能在规范化后的 token 顺序上做 token-wise 运算；`Linear`、MLP、RMSNorm 满足要求，BatchNorm 等跨 token 耦合算子不满足。

## 容量溢出与退化场景

- `overflow_mode="passthrough"`：没有任何路由槽通过容量裁决的 token，直接以输入 hidden state 作为输出。
- `overflow_mode="drop"`：此类 token 输出为零。
- `overflow_mode="residual"`：所有 token 都在专家输出上叠加输入 hidden state。
- 全批次涌向单一专家时，超容量 token 直通，辅损失按全局路由占比计算。
- 所有门控分数完全相等时，按“小专家编号 + 小 token id”稳定裁决。
- 空副本返回 `[0, hidden]` 输出、空的局部辅损失；全局辅损失仍由计划携带，不出现 `NaN`。
- 未被任何 token 选中的专家不会被调用，也不会产生空张量批量算子。

## 复杂度

- 路由/分发只保存 `O(num_tokens * top_k)` 个路由槽，不构造 `tokens × experts` 的稠密专家激活。
- 容量裁决按专家桶做 `topk`，仅在边界并列时对并列 token id 排序；常规开销随总 token 数线性增长。
- 聚合按专家循环（循环数由 `num_experts` 决定），不按 token 循环。

## 测试

```bash
python -m unittest discover -s tests -v
```

测试覆盖：TopK 并列、容量并列、全批次单专家、空副本、任意分片加乱序的重组、辅损失统计合并、前向输出以及专家权重梯度一致性。
