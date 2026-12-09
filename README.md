# ZINB 计数统计模块

纯标准库实现，可直接导入 `zinb_stats`，也可通过 `count_stats`、`zi_count_stats`、`zero_inflated_count_stats` 或发行名包 `w10b3_124889a376` 导入。

## 模型约定

设 `y` 为非负整数计数，`t > 0` 为暴露量/偏移，`m > 0` 为预测均值参数，则条件负二项均值为：

```text
lambda = t * m
Var(Y) = lambda + alpha * lambda^2
```

其中 `alpha >= 0` 为 NB2 离散度；`alpha = 0` 是 Poisson 极限。零膨胀模型为：

```text
P(Y=0)    = pi + (1-pi) * NB(0; lambda, alpha)
P(Y=y>0)  = (1-pi) * NB(y; lambda, alpha)
```

`pi` 范围为 `[0, 1]`。所有计算使用 `log1p`、分组 `lgamma` 差分、对数混合和稳定归约，避免零值、极小离散度、极大离散度及大计数下的 `log(0)`、溢出和非数。

## 快速使用

```python
from zinb_stats import ZINBAccumulator, accumulate

shard_a = accumulate(
    counts=[0, 1, 8],
    exposure=[1.0, 2.0, 0.5],
    mu=[0.4, 1.0, 3.0],
    zero_inflation=0.2,
    dispersion=0.5,
)
shard_b = accumulate([0, 12], [1.0, 4.0], [0.1, 2.0], 0.2, 0.5)

total = shard_a + shard_b
print(total.total_log_likelihood)
print(total.residual_deviance)
print(total.score_statistics)       # (score_pi, score_alpha)
print(total.overdispersion_test)
```

`update()` 支持批量增量追加；`merge()`、`combine()`、`+` 支持任意分片归并。合并要求两个累加器的 `pi` 和 `dispersion` 相同。

常用别名：

```python
acc.add_batch(...)
acc.log_likelihood
acc.deviance
acc.score                 # (score_pi, score_dispersion)
acc.overdispersion_test   # score、information、z、p 值、LR 指标
```

单批函数：

```python
from zinb_stats import (
    zinb_log_likelihood,
    zinb_residual_deviance,
    zinb_score_statistics,
    zinb_overdispersion_test,
)
```

参数名支持 `exposure` / `exposures` / `offset`，以及 `mu` / `means` / `predicted_mean`。`alpha` 和 `pi` 也可作为 `dispersion`、`zero_inflation` 的关键字别名。

## 统计量定义

- `total_log_likelihood`：所有记录 ZINB 对数概率之和。
- `residual_deviance`：固定 `pi` 时，零计数与饱和点质量比较、正计数与饱和 NB 均值 `lambda=y` 比较得到的非负残差偏差。
- `nb_residual_deviance`：仅 NB 分量、不含零膨胀点质量的残差偏差。
- `score_statistics`：总对数似然对 `(pi, alpha)` 的一阶导数。
- `overdispersion_test`：Cameron--Trivedi 型单边得分检验（`H0: alpha=0`），并附带 `2*(loglik - null_loglik)` 的似然比指标；零膨胀不为零时零模型为同 `pi` 的 ZIP。

结果对象同时保留历史字段名 `poisson_log_likelihood`，并提供 `null_log_likelihood` 别名。

残差偏差逐记录取非负值，在 `y = lambda`（正计数）或模型零概率为 1（零计数）时归零。

## 数值与合并特性

- 每个记录的对数似然和残差偏差都是局部可加量；主统计量使用补偿求和，批量更新与树状/链式合并不会重新物化记录。
- 小 `alpha` 的 `lgamma(y+1/alpha)-lgamma(1/alpha)` 使用 Stirling 展开和 Bernoulli 修正；大 `alpha` 改用 `lgamma(y+1+1/alpha)-lgamma(y+1)` 与 digamma 级数，避免两个巨大量相减。
- `log1p(alpha*lambda)/alpha` 在 `alpha*lambda` 极小时使用级数展开。
- 零膨胀对零计数使用 `logaddexp(log(pi), log1p(-pi)+NB(0))`；`pi` 端点不会触发 `log(0)` 崩溃。
- 非法计数、非正暴露量、非正均值、越界概率和负/非有限离散度均抛出确定性的 `TypeError` 或 `ValueError`。

模块不复制输入批次，只保存固定数量的合并状态；对 500 万条记录的单批处理不会额外构造逐记录列表。实际吞吐取决于 Python 版本、CPU 和计数是否落在内置小计数表范围内。
