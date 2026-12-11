# signal_monitor

纯 C++20 标准库实现的在线动态区间截断与历史极值统计组件。面向单核、大数组、大量混合区间操作的实时信号监控场景。

## 能力

- 区间 `chmin`：`a[i] = min(a[i], upper)`
- 区间 `chmax`：`a[i] = max(a[i], lower)`
- 区间加法：`a[i] += delta`
- 区间和：返回 `__int128`，避免六十四位累加溢出
- 区间当前最大值 / 最小值
- 区间历史最大值：每个位置从初始化到当前出现过的最大值，再对区间取最大值

区间统一使用 **0-based 半开区间 `[l, r)`**。非法下标、负下标、`l > r`、越界以及更新空区间都会抛出 `std::out_of_range`。元素值或惰性增量发生 64 位溢出时抛出 `std::overflow_error`。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

也可直接作为头文件组件使用：

```cpp
#include "signal_monitor.hpp"
```

CMake 目标：`signal_monitor::signal_monitor`。

## 使用示例

```cpp
#include "signal_monitor.hpp"
#include <cstdint>
#include <vector>

std::vector<std::int64_t> signal{4, -2, 9, 1};
signal_monitor::RangeSignalEngine engine(signal);

engine.range_chmin(0, 4, 3);              // [4, -2, 3, 1]
engine.range_chmax(1, 3, 0);              // [4, 0, 3, 1]
engine.range_add(2, 4, 5);                // [4, 0, 8, 6]

signal_monitor::sum_type sum = engine.range_sum(0, 4);  // 18
std::int64_t current_max = engine.range_max(0, 4);      // 8
std::int64_t historic_max = engine.range_historical_max(1, 4); // 9
```

常用别名：

- 类名：`SignalMonitor`、`DynamicIntervalEngine`、`SegmentTreeBeats`
- 方法名：`chmin`、`chmax`、`add`、`sum`、`max`、`min`、`history_max`
- 路径也可使用 `dynamic_interval.hpp` 或 `segment_tree_beats.hpp`

## 实现与复杂度

- 顶层为 Segment Tree Beats，维护区间和、最大值/次大值/数量、最小值/次小值/数量。
- 底层叶子是固定大小的小块，块内直接维护当前值与逐元素历史峰值，避免为五百万元素保存完整递归节点元数据。
- 内部惰性标记拆成两部分：紧凑的当前变换 `clamp(x + add, lower, upper)`，以及精确的历史峰值函数。下传时按子节点当前阈值求值，因此历史统计不依赖类别路径假设。
- 历史峰值函数使用分段线性表示，并在规模过大时自动向子节点物化，限制单个节点的标记规模。
- 区间更新和查询为均摊 `O(log n)`；`chmin/chmax` 的额外递归由 Segment Tree Beats 势能分析摊还。
- 目标规模下内存为 `O(n)`，实测约 190 MiB，低于 420 MiB 限制。

## 压测

```bash
./build/signal_monitor_benchmark 5000000 500000 20261211
./build/signal_monitor_benchmark 5000000 500000 20261211 baseline
```

本机 Apple Clang 21、`-O3 -DNDEBUG` 下的一次结果：

```text
n=5000000 q=500000 build_seconds≈0.04 query_seconds≈5.58
maxrss≈191 MiB

n=5000000 q=100000 engine_seconds≈1.24
n=5000000 q=100000 linear_seconds≈67.15   # 约 54 倍加速
```

50 万次操作下按同一线性参照外推约 335 秒；组件实测约 5.58 秒，约为 60 倍加速。两种模式的校验和一致。测试程序会同时输出校验和，可直接与 `baseline` 模式的线性参照结果对照。

## 测试覆盖

- 120 组随机小数组，每组 1800 次混合操作，逐次与暴力参照核对区间和、当前最大值和历史最大值
- 非法下标、反向区间、越界区间校验
- 超过 64 位范围的区间和，以及 `__int128` 十进制输出
