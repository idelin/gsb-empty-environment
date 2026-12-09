在线灰度分流与自动早停决策平台需要在实验全周期内对每个新到达的样本批次持续输出置信区间与显著性值，允许业务方在任意时刻窥视并提前终止实验。旧版监控模块沿用固定样本量思路，上线后造成严重误报风暴：在零差异对照仿真下，持续窥视导致实际一类错误率膨胀至名义显著性水平的数倍以上；显著性值随样本增加忽大忽小，无法维持单调不增的随时有效语义；更严重的是，同一批实验日志若按不同分片顺序归并，算出的置信边界竟彼此不同；而将业务指标从元换算为分或整体加上常量基线后，相对显著性与置信宽度未能保持精确的平移与尺度协变。请为该决策平台实现可导入的纯 Python 标准库序贯统计监控模块，支持流式逐批更新、多臂同时校正与分片状态合并。模块必须经受严格数值仿真与不变量验收：在零假设长序列任意早停仿真中，全局一类错误率严格受控于设定阈值之内；显著性序列随信息累积单调非增且恒落于零到一区间，置信区间中心随样本平移同量平移、半宽随正缩放严格一次齐次且随样本增长稳定收缩；任意同分布样本置换与树形分片合并下最终状态精确等价；内存常数级，对零方差、单样本及非法置信水平参数返回确定性边界结果。

## 交付模块

- `sequential_monitor.py`：纯 Python 标准库核心模块，可直接 `import sequential_monitor`。
- `sequential_monitoring.py`、`seq_monitor.py`、`sequential_stats.py`：常用导入别名，均重新导出核心 API。
- `tests/test_sequential_monitor.py`：`unittest` 不变量与回归测试。
- `scripts/run_acceptance.py`：确定性零假设仿真和全部题目不变量验收脚本。

## 快速使用

```python
import sequential_monitor as sm

monitor = sm.SequentialMonitor(
    confidence_level=0.95,
    null_value=0.0,
    alpha=0.05,
    look_allocation_mass=0.5,  # 保守的望远镜权重预算；可设为 1.0
)

for batch in batches:
    snapshot = monitor.update(batch)
    print(snapshot.p_value, snapshot.confidence_interval)
    if snapshot.significant:
        break

state = monitor.to_state_dict()
restored = sm.SequentialMonitor.from_state_dict(state)
```

多臂 Bonferroni 校正：

```python
multi = sm.MultiArmSequentialMonitor(["control", "treatment_a", "treatment_b"], alpha=0.05)
snapshot = multi.update({
    "control": control_batch,
    "treatment_a": a_batch,
    "treatment_b": b_batch,
})
print(snapshot.global_p_value, snapshot.adjusted_p_values)
```

A/B 双样本 Welch 比较与多处理臂对照：

```python
comparison = sm.TwoArmSequentialMonitor(0.95)
comparison.update(treatment_batch, control_batch)

multi_comparison = sm.MultiArmComparisonMonitor(["a", "b"], control_name="control")
multi_comparison.update({"control": control_batch, "a": a_batch, "b": b_batch})
```

分片合并：

```python
merged = shard_1.merge(shard_2).merge(shard_3)
# 或树形合并；MomentSummary 的精确分式矩与单调证据最小值满足结合/交换律
```

## 统计保证

- 每批是一个编号为 `k` 的窥视点；当前累积数据使用精确分式矩计算 Student-t 双侧 p 值。
- 权重为 `w_k = m / (k(k+1))`，其中 `sum_{k>=1} 1/(k(k+1)) = 1`。
- 对外显著性为 `P_t = min(1, min_{k<=t} q_k / w_k)`，因此随批次单调非增且位于 `[0,1]`。
- 对任意基于该过程的早停时间，零假设下拒绝概率不超过 `alpha * sum w_k <= m * alpha`；默认 `m=0.5` 提供额外数值安全余量。
- 多臂使用 Bonferroni：`p_adj = min(1, K * p_arm)`，联合一类错误由并集界控制。
- 矩使用 `Fraction` 保存 `n`、`sum(x)`、`sum(x^2)`，不保存样本；置换和树形合并的状态结果精确一致。
- 单臂区间中心为样本均值，双样本比较区间中心为均值差；半宽由同一精确矩和 t/Welch 临界值得到。数据做 `x' = a x + b`（`a>0`）且估计目标/原假设同步变换时，中心满足平移/缩放协变，半宽满足一次齐次。
- 零方差返回点区间和确定性 p；单样本不做方差估计，返回 `p=1` 与点边界；非法置信水平在非严格模式映射到确定性边界，`strict_confidence=True` 时抛出 `ValueError`/`TypeError`。

## 验证命令

```bash
python3 -m unittest discover -s tests -v
python3 scripts/run_acceptance.py
python3 scripts/run_acceptance.py --quick
```

验收脚本使用固定随机种子，包含单臂连续早停、随机停止、三臂 Bonferroni 零假设仿真，以及单调性、区间收缩、仿射协变、置换/树形合并、JSON 往返和边界条件检查。
