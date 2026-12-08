# Waveform Conformal Decimation

面向传感器波形诊断宿主的高性能折线保形抽稀模块。核心算法为带精确平局规则的
Ramer–Douglas–Peucker 垂直距离抽稀，C 核心通过 CPython buffer/strides 接口直接
读取 NumPy 数组或其他一维 buffer，不复制非连续步长视图；运行时不强制依赖 NumPy。

## 快速使用

```python
import numpy as np
from waveform_decimator import decimate_indices

t = np.arange(5_000_000, dtype=np.float64) * 0.001
y = np.sin(t * 120.0)

indices = decimate_indices(t, y, tolerance=1e-3)
t_selected = t[indices]
y_selected = y[indices]
```

`indices` 为排序后的 `int64` 原始下标。默认优先使用编译好的 C 扩展；扩展不可用时
自动回退到语义相同的纯 Python 实现。也可显式指定：

```python
decimate_indices(t, y, 0.01, backend="native")  # 强制 C 核心
decimate_indices(t, y, 0.01, backend="python")  # 纯 Python 参考实现
```

常用别名包括 `decimate`、`rdp_indices`、`rdp_simplify`、`thin_indices`、
`perpendicular_decimate` 和 `decimate_waveform`。顶层兼容模块包括 `solution.py`、
`waveform_decimation.py`、`decimator.py`、`rdp.py`、`waveform.py` 和
`polyline_decimator.py`。

需要同时取得保留波形时：

```python
t_keep, y_keep, indices = decimate_waveform(t, y, 0.01, return_arrays=True)
```

## 契约语义

对当前段 `[lo, hi]`，令 `dt = t[hi] - t[lo]`、`dy = y[hi] - y[lo]`，候选点
`i` 的垂直距离按与参考实现一致的双精度运算顺序计算：

```text
cross = dy * t[i] - dt * y[i] + t[hi] * y[lo] - y[hi] * t[lo]
distance = abs(cross) / hypot(dt, dy)
```

- 每段扫描全部内部点，选择距离最大的下标。
- 距离相等时严格使用第一个达到最大值的下标，即较小下标优先。
- 仅当最大距离严格大于 `tolerance` 时分裂；等于容差视为满足“不超过容差”。
- 分裂点加入输出，并继续处理左右两段；最终下标按原顺序排列。
- 精确共线点的距离为零；容差为非负时共线段只保留首尾。
- 重合时间戳导致 `dt == 0` 时，公式自然退化为到竖直连线的水平距离；若首尾坐标
  完全重合（零长度线段），使用到公共端点的欧氏距离作为奇异边界回退。
- `NaN` 或时间戳中的非数值点作为分段隔离符并保留在输出中；相邻有限区间独立执行
  同一抽稀契约。
- 支持 `float16/float32/float64`、有符号/无符号整数和布尔 dtype；`float64`
  双精度路径针对连续与 strided 访问做了内联优化。

## 构建与测试

```bash
python -m pip install -e .
# 或仅构建当前解释器的原地扩展：
python setup.py build_ext --inplace

python -m pytest -q
python tools/run_contract_tests.py   # 无 pytest 时的离线契约运行器
python benchmarks/benchmark.py --mode sensor --reference
```

C 核心还带有独立递归 oracle 与 2000 组随机边界对比：

```bash
clang -std=c11 -O3 -Iwaveform_decimator \
  tools/c_core_check.c waveform_decimator/rdp_core.c \
  -o "$TMPDIR/c_core_check" -lm
"$TMPDIR/c_core_check" bench
```

## 性能与内存

在 Apple Silicon、Python 3.12、NumPy 2.3 上的本地验证中，500 万点平滑波形相对
list 支撑的纯 Python 参考为 `54.79s` vs `0.953s`（约 `57.5x`）；共线负载的
NumPy 标量参考对比曾达到约 `108–159x`。C 核心使用位图记录保留下标（500 万点约
`0.625 MiB`）和对数深度调度栈，不复制输入数组；输出直接填入紧凑 `int64`
`bytearray`，再由 NumPy 以 buffer 视图包装。

可复现命令：

```bash
python benchmarks/benchmark.py --mode collinear --reference
python tools/list_reference_bench.py 5000000 smooth
```

## 目录

- `waveform_decimator/_core.py`：Python API、参数校验、纯 Python 参考与后端回退。
- `waveform_decimator/_native.c`：CPython buffer/strides 扩展封装。
- `waveform_decimator/rdp_core.c`：纯 C 调度、垂直距离、边界与输出收集。
- `tests/`：契约、随机等价、strided/dtype 和 API 测试。
- `benchmarks/`：500 万点性能与参考对比脚本。
- `tools/`：C oracle、多场景探针和离线测试运行器。
