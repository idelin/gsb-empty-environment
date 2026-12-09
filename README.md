云原生资源账单计费核对与大规模音视频并发会话峰值审计宿主，需维护高达 800 万条带 64 位有符号整数起止时间戳与整型权重的左闭右开时间区间集合，支持批量写入、按编号动态撤回已登记区间，并高频回答三类查询：给定窗口内的最大并发重叠权重与峰值最早时刻、窗口内被至少一条活跃区间覆盖的合并有效总时长，以及与窗口重叠的活跃区间数。线上监控发现，会话高度重叠（单时刻并发超十万）或存在横跨全天的超长尾区间时，现役模块在 400 万区间叠加动态增删与 30 万次混合查询下耗时超 24 秒；区间端点紧邻、出现零长度区间或时间戳逼近 64 位整型极值时，合并时长与并发统计频发差一错误与溢出；峰值工作内存突破 2.6 吉字节。面向该 C++ 宿主，需交付可嵌入的高性能时间区间批量重叠统计与动态合并查询模块：全部峰值并发权重、峰值最早时刻、合并总时长及重叠计数须严格遵循左闭右开语义，支持全范围 64 位时间戳而不溢出；起点大于终点的非法区间、撤回不存在编号及空集合查询须安全报错或返回零；单核 400 万初始区间、50 万次增删加 30 万次混合查询总耗时不超 480 毫秒，较常规参照提速至少 40 倍，峰值工作内存控制在 360 兆字节以内。

## 交付内容

- `src/interval_audit.hpp`：仅依赖 C++17 标准库的 header-only 模块 `interval_audit::IntervalAudit`。
- `tests/test_interval_audit.cpp`：基础语义、端点邻接、零长度、`INT64_MIN/MAX`、10 万并发、在线随机差分和批量随机差分测试。
- `benchmark/bench_interval_audit.cpp`：题面规模基准，输出构建、增删、查询、总耗时、线程 CPU 时间、峰值 RSS 和校验和。
- `CMakeLists.txt`：构建 `interval_audit` 接口库、`interval_tests` 与 `interval_bench`，并注册 CTest。

## 快速使用

```cpp
#include "interval_audit.hpp"

using namespace interval_audit;

IntervalAudit audit;
uint64_t id = audit.add(100, 200, /*weight=*/3);
audit.add(150, 250, 2);

AuditResult result = audit.query(120, 220);
// result.max_weight       窗口内最大加权并发
// result.peak_time        达到最大值的最早左闭时刻
// result.covered_duration [120,220) 内至少被一个非空区间覆盖的长度
// result.overlap_count    与 [120,220) 相交的活跃非空区间数

audit.remove(id); // 编号不存在或已撤回时返回 false，不抛异常
```

批量写入可移动传入：

```cpp
std::vector<IntervalInput> batch = {
    {INT64_MIN, INT64_MAX, 1},
    {0, 10, 4},
};
audit.bulk_insert(std::move(batch));
```

`add(start, end, weight)` 在 `start > end` 时抛出 `InvalidIntervalError`；`start == end` 按空的左闭右开区间登记编号，不参与并发、覆盖或相交计数。`remove` 对未知编号、重复撤回返回 `false`。查询在空集合、空窗口或无交集时返回零值；无覆盖但窗口合法时，`peak_time` 返回查询左端点，因为零并发在整个半开窗口上都成立且左端最早。

## 语义与溢出处理

- 时间戳先做保序映射 `uint64_t key = static_cast<uint64_t>(int64_t(t)) ^ (1ULL << 63)`，把有符号 64 位顺序映射到无符号域；端点差使用无符号减法，`[INT64_MIN, INT64_MAX)` 的长度为 `UINT64_MAX`，不会发生有符号溢出。
- 事件顺序按左闭右开处理：坐标 `x` 处的起点在 `[x, next)` 生效，终点在 `x` 处失效；查询右端等于某端点时不包含该端点之后的段。
- 峰值比较在相同最大权重时保留最早坐标；查询左边界落在某个基本段内部时，该段的候选峰值时刻裁剪为查询左端点。
- 合并时长按相邻压缩坐标形成的基本段长度求和，仅累计覆盖计数大于零的段；边界查询只裁剪首尾段。
- 重叠数使用半开区间不交条件推导：非空区间满足 `overlap = count(start < R) - count(end <= L)`；零长度区间不计入相交。

## 数据结构

模块采用“紧凑分块坐标序列 + 块间惰性线段树”：

- 批量写入时排序端点事件并线性扫描，直接生成每个相邻端点段的当前权重和覆盖数，避免逐区间更新。
- 每个块保存 64 个基本段的起点、加权并发、覆盖数和起点计数，使用紧凑 `ChunkArray`，减少节点指针和分配开销。
- 块间使用递归惰性线段树维护最大权重及最早峰值、覆盖数最小值与最小覆盖长度；整块增删通过懒标记 O(log M) 完成。
- 在线新端点会分裂对应基本段并继承当前状态；块过大时分裂，保证边界更新只触及常数个段。
- 撤回按登记编号找到原始区间，执行反向权重/覆盖更新和起点计数回退。

复杂度（`B=64` 为块常数）：批量构建 `O(N log N)`；单次增删和查询为 `O(B + log K)`，其中 `K` 为唯一端点数；内存为 `O(N + K)`。

## 构建与验证

```sh
cmake -S . -B build-perf -DCMAKE_BUILD_TYPE=Release
cmake --build build-perf --parallel
ctest --test-dir build-perf --output-on-failure
./build-perf/interval_bench 4000000
```

测试包含朴素逐时刻模型的随机差分，覆盖动态插入、删除、批量构建、重复撤回、紧邻端点、零长度、`INT64_MIN/MAX` 和单坐标 100001 并发。基准输出的 `cpu_total_ms` 为线程 CPU 时间，`peak_rss_mib` 来自 `getrusage(RUSAGE_SELF)` 的最大常驻集；在共享高负载主机上应优先参考 CPU 时间和多次运行。
