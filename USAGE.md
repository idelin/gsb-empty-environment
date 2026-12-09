# seqclosed 使用说明

`seqclosed` 是面向 Python 宿主的高性能离散事件序列闭频繁子序列挖掘模块。热路径由 C++17 实现并通过 `ctypes` 调用，Python 层负责输入校验、紧凑打包、结果封装和平台回退。

## 快速开始

```python
from seqclosed import mine_closed_sequences

sequences = [
    [0, 1, 2, 1, 3],
    [0, 1, 2, 3],
    [0, 2, 1, 3],
]

patterns = mine_closed_sequences(
    sequences,
    min_support=2,
    max_length=4,
    max_gap=1,          # 默认表示相邻匹配事件之间最多跳过 1 个事件
    gap_mode="skipped", # 也可使用 "distance"，此时 max_gap 是下标差上限
)

for item in patterns:
    print(item["pattern"], item["support"], item["first_position_mean"])
```

根目录的 `solution.py` 提供相同入口：

```python
from solution import mine_closed_sequences
```

## 返回结构

函数返回 `list[ClosedPattern]`。`ClosedPattern` 是 `dict` 子类，同时支持属性访问：

- `pattern`: `list[int]`，闭模式事件序列；
- `support`: `int`，包含该模式的输入序列数（序列支持度，不是事件出现次数）；
- `first_position_mean`: `float`，各支持序列中最早合法匹配起点的零基下标均值；
- `first_position_sum`: 挂在记录对象上的整数位置和，可用于精确复算均值。

结果固定按 `(-support, pattern)` 排序，即支持度降序、同支持度按整数元组字典序升序。

## 约束语义

- `min_support` 必须是正整数，表示绝对序列支持度。
- `max_length=None` 表示不限制模式长度；否则必须为正整数。
- `max_gap=None` 表示不限制间隔。
- 默认 `gap_mode="skipped"`：若相邻模式事件匹配位置为 `i < j`，要求
  `j - i - 1 <= max_gap`；`max_gap=0` 表示必须相邻。
- `gap_mode="distance"`：要求 `j - i <= max_gap`。
- 空内层序列合法且不贡献支持度；空序列集 `[]` 抛出 `ValueError`。
- 负事件编号、非整数事件编号、非法参数类型或越界间隔抛出明确异常。
- 原生核心会对内容完全相同的输入序列做精确哈希分桶与逐事件校验，并按原始重复次数加权；因此重复模板只计算一次，但输出支持度和首次位置和仍按全部输入序列统计。

## 紧凑 CSR 输入

百万序列、千万事件场景建议直接使用扁平缓冲区，避免嵌套 Python 整数列表的额外拷贝：

```python
import array
from seqclosed import mine_flat_sequences

events = array.array("I")
offsets = array.array("Q", [0])
for sequence in sequences:
    events.extend(sequence)
    offsets.append(len(events))

result = mine_flat_sequences(events, offsets, min_support=10_000,
                             max_length=3, max_gap=3)
```

传入 `list[array.array("I")]` 或 `list[list[int]]` 时，Python 层会自动打包为 `uint32` 事件数组和 `uint64` 偏移数组。

## 原生库与回退

- macOS arm64 预置 `seqclosed/libseqclosed_core.dylib`。
- 若平台库缺失，导入时会尝试使用 `clang++`、`c++` 或 `g++` 从 `native/seqclosed_core.cpp` 编译。
- 设置 `backend="pure"` 可强制使用无依赖纯 Python 精确实现；`backend="native"` 强制原生核心；默认 `backend="auto"` 在原生库不可用时回退纯 Python。

## 验证

```bash
# C++ 独立黄金枚举差分测试（896 组随机/边界用例）
clang++ -std=c++17 -O2 -Wall -Wextra tests/test_core.cpp \
  -o "${TMPDIR:-/tmp}/test_core"
"${TMPDIR:-/tmp}/test_core"

# Python 正确性与参数测试
pytest -q tests/test_seqclosed.py

# 目标规模 Python 基准
python benchmarks/bench_python.py --format array \
  --sequences 1000000 --events 12000000 \
  --mode repeat --min-support 10000 \
  --max-length 3 --max-gap 3
```

C++ 核心还通过了 AddressSanitizer/UBSan 差分测试和直接链接发布动态库的 ABI 测试。
