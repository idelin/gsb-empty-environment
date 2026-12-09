贝叶斯后验采样诊断与强化学习回报评估库需要从多条存在强时间自相关的长序列中，实时估计平稳均值、长期方差、积分自相关时间及有效样本量。产线排查时接连发现致命数值缺陷：当序列存在强周期振荡或长程正负交替相关时，截断滞后累加后的长期方差频繁跌成负数，导致有效样本量变成负值或无穷大；若序列整体加上百万级常量偏移，自协方差估计出现严重灾难性抵消，长期方差与有效样本量彻底崩溃；将序列整体乘以任意正缩放因子时，有效样本量发生偏移而长期方差不满足精确二次齐次；此外，多条独立链并行计算后归并时，跨链边界的虚假拼接引入人为相关，扭曲整体诊断结论。请为该评估宿主打造可导入的纯 Python 标准库时序自相关诊断模块，支持单链流式分块摄取与多链无污染汇总。模块必须严格满足：长期方差在任意合法自相关结构下严格非负，有效样本量恒大于零且对白噪声序列收敛至真实样本数；序列整体平移常量后自相关函数、长期方差与有效样本量绝对不变；整体正缩放后长期方差严格二次齐次而有效样本量完全不变；多链任意重排合并结果精确一致且严禁跨链边界串扰；单链百万采样点须在有界内存与秒级时间内完成，对全常量链、过短序列及非有限值返回确定性退化诊断。

## 实现

核心模块为 `autocorr_diagnostics.py`，仅使用 Python 标准库，兼容 Python 3.10+。测试位于 `tests/test_autocorr_diagnostics.py`。

```python
from autocorr_diagnostics import ChainDiagnostics, merge_diagnostics, diagnose_series

# 完整序列；auto 会按样本长度和 lag-1 相关性选择带宽
report = diagnose_series(samples, max_lag="auto", acf_lags=32)
print(report.mean, report.long_run_variance, report.autocorrelation_time, report.ess)

# 单链流式分块
chain = ChainDiagnostics(max_lag=1023, acf_lags=32, chain_id="chain-1")
for chunk in data_stream:
    chain.add_chunk(chunk)
report = chain.result()

# 多链独立归并；不会创建跨链滞后对
merged = merge_diagnostics([chain_a.result(), chain_b.result(), chain_c.result()])
```

`DiagnosticResult` 同时提供 `tau`、`ess`、`lrv`、`autocorr_time`、`effective_n` 和 `to_dict()` 别名。`autocorrelation_function(values, max_lag=32)` 可单独返回 ACF。

## 数值方法

对中心化序列 `y` 和 Bartlett 窗 `w_k = 1 - k / M`（`0 <= k < M`），长期方差估计为

`L = (1/n) * sum_{t,s} w_{|t-s|} y_t y_s`。

三角窗的 Toeplitz 矩阵是 Fejér 半正定核；其二次型可分解为滑动窗和平方和：

`sum_{t,s} w_{|t-s|} y_t y_s = (1/M) * sum_q (sum_{t in window q} y_t)^2 >= 0`。

因此长期方差来自非负平方和，而不是可能因截断噪声变负的滞后累加。流式滚动窗使主估计为 `O(n + M)` 时间、`O(M + acf_lags)` 工作内存；ACF 向量按请求的滞后数额外使用 `O(n * acf_lags)`。

积分自相关时间和 ESS 使用同一组充分统计量：

`tau = Q / M2`，`ESS = n / tau = n * M2 / Q`，

其中 `M2 = sum (x_t - mean)^2`、`Q` 是上述非负核二次型。链内统计以首样本为平移参考并使用 Welford/`math.fsum` 校正，避免百万级偏移下的灾难性抵消。多链归并按块对角方式求和各链 `M2` 与 `Q`，使用 `math.fsum` 和规范化原因排序，因此输入顺序不影响结果，且不存在跨链边界相关。

## 验证

```bash
python3 -m unittest discover -s tests -v
GSB_RUN_BENCHMARK=1 python3 -m unittest tests.test_autocorr_diagnostics.MillionSampleBenchmarkTests -v
```
