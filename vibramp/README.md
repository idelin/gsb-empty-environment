# vibramp

高性能滑动窗口标准化近邻检索（self-join matrix profile）与异常子段定位模块。

## 特性

- 输入连续浮点时间序列，输出每个滑窗的最小 z 标准化欧氏距离、最近邻起始下标，
  以及全局最异常子段起始下标。
- 自匹配邻域排除（默认排除半径 `m // 2`，可配置）。
- 精确处理：
  - 含 `NaN` / `+Inf` / `-Inf` 的缺口窗口（标记为无效，距离 `inf`、下标 `-1`）；
  - 平坦零方差窗口；
  - 亿级直流偏移（先全局平移到小坐标再做统计与点积）；
  - 等距并列时取最小下标（升序扫描 + 严格小于）。
- 数值与双精度朴素滑窗参照一致，最大相对误差约 `1e-13`（要求 `< 1e-9`）。
- C 内核（ARM NEON / x86 AVX2 / 纯标量三套路径），经 `ctypes` 加载，
  首次导入自动 JIT 编译一次并缓存；无编译器时自动回退到 NumPy 实现。

## 安装与依赖

仅依赖 NumPy 与系统 C 编译器（macOS 自带 clang，Linux 通常为 gcc/clang）。
将 `vibramp/` 目录放入工程即可直接 `import vibramp`，无需手动编译。

## 接口

```python
from vibramp import matrix_profile, locate_anomaly

result = matrix_profile(series, window=128, exclusion=None)
result["distances"]      # np.float64[n-m+1]，每个窗口的最小标准化欧氏距离
result["neighbours"]     # np.int64[n-m+1]，最近邻窗口起始下标（无候选时 -1）
result["anomaly_index"]  # int，距离最大的窗口起始下标（全部无效时 -1）

locate_anomaly(series, 128)  # 仅返回最异常子段起始下标
```

- `series`：1-D 数组，或 2-D `(长度, 通道数)` 多维序列。多维时逐通道计算，
  聚合距离取各通道逐元素最大值（最保守异常分），`return_all=True` 可取得每通道结果。
- `window`：窗口长度 `m`，目标范围 64–1024，任意正整数均可。
- `exclusion`：自匹配排除半径，候选 `j` 满足 `|i-j| <= exclusion` 时被排除。

## 数值语义

窗口 `i` 仅当其全部元素有限且样本方差严格为正才有效。对有效窗口对 `(i, j)`：

```
corr = ( <Wi,Wj> - m*mean_i*mean_j ) / (m*std_i*std_j)   # 裁剪到 [-1, 1]
dist = sqrt( max(0, 2*m*(1-corr)) )
```

滚动点积采用 STOMP 递推并双缓冲，配合自适应周期重锚（短窗口每 1–64 行、
长窗口每 128–512 行全量重算），把浮点漂移限制在 `1e-13` 量级，
同时保证缺口不会污染递推。

## 性能与内存

精确 self-join 的固有复杂度为 O((n-m+1)^2)。在 Apple Silicon 单核上：

- 相对同等双精度朴素参照（O(w^2*m)）实测提速约 40–52 倍（要求 >= 30 倍）。
- 100 万点峰值额外工作内存约 47 MB，连同输出约 62 MB（上限 128 MB）。
- 所有缓冲每次调用内分配并释放，连续高频调用无泄漏、无崩溃。

## 测试

- C 层（无需 Python）：见 `../tests/test_core.c`、`tests/test_drift.c`、
  `tests/bench_big.c`。
- Python 层：`python tests/test_vibramp.py`（含独立 NumPy 参照逐点比对）。
