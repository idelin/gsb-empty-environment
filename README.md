# extsort — 外部多路归并排序引擎

零外部依赖的 C++17 静态库，在严格受限的内存预算与可注入块存储之上，对任意规模的
变长键值记录执行稳定外部排序，并支持流式预聚合与 Top-N 提前截断。

## 特性

- **两阶段外部排序**
  - 阶段一：基于 K 路选择树的 **Replacement Selection** 顺串生成。新记录键
    `>=` 当前顺串刚输出的最大键时并入当前顺串，否则冻结到下一顺串；相等键通过
    引擎附加的单调序列号严格保持输入稳定序。随机输入下平均初始顺串长度约为内存
    帧数的 **2 倍**（实测 1.99x）。
  - 阶段二：受内存页数限制的**受限扇入多轮 K 路归并**，每轮同样用选择树挑出
    全局最小，直到只剩一个顺串后流式输出。
- **流式预聚合**：`Sum / Min / Max / First`，在最终归并趟中按相等键即时合并，
  无需物化全部分组。
- **Top-N 提前截断**：最终输出达到 N 条记录（或 N 个分组）即停止读取。
- **硬内存预算**：记录帧与 I/O 页缓冲由同一个 `MemoryTracker` 记账。单条记录
  不超过预算时，引擎占用峰值不超过 `memory_budget`；单条超长记录在所有其他帧
  排空后单独通过（此时仅有该记录在飞），不会崩溃。
- **可注入块存储**：`IBlockStore` 抽象隔离 I/O。自带
  - `TempFileBlockStore`：临时目录 + 分页文件，RAII 析构零残留，异常/提前中止
    也会清理所有块；
  - `InMemoryBlockStore`：纯内存实现，便于测试与无文件系统环境。
- **边界安全**：空输入、单记录、全相等键、零长度键/值、仅够 2 路归并的极小预算、
  数倍于预算的超长记录均安全处理。

## 构建

要求 C++17（默认用 GCC/Clang），编译选项含
`-Wall -Wextra -Wconversion -Werror -pedantic`，无任何第三方依赖。

```bash
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

产物：

- `libextsort.a`：可导入的静态库，公共头位于 `include/extsort/`。
- `extsort_tests`：18 个测试（含 2 万次选择树穷举、与 `std::stable_sort` 全序
  对比、内存硬上限、临时文件零残留、极端边界）。
- `extsort_demo`：10 万条记录的端到端示例。

## 用法

```cpp
#include "extsort/sorter.hpp"
#include "extsort/block_store.hpp"
#include "extsort/source_sink.hpp"

using namespace extsort;

TempFileBlockStore store;                 // 也可替换为自定义 IBlockStore
SortConfig cfg;
cfg.memory_budget = 64 * 1024;            // 64 KiB 硬预算
cfg.page_size     = 4096;
cfg.aggregate     = Aggregate::Sum;       // 可选
cfg.top_n         = 10;                   // 可选，0 表示不限制

CallbackSource source([&](Record& out) { /* 拉取一条，结束返回 false */ });
CallbackSink sink([&](const Record& r) { /* 消费一条；false 中止 */ });

ExternalSorter sorter(store, cfg);
SortStats stats;
sorter.sort(source, sink, &stats);
```

输入实现 `IRecordSource::next(Record&)`，输出实现 `IRecordSink::emit(const Record&)`；
库同时提供 `VectorSource/VectorSink` 与 `CallbackSource/CallbackSink` 适配器。
记录的线格式为 `u32 键长 | 键 | u32 值长 | 值 | u64 序列号`，分页读写，超长记录
按页分片流转，不触发等长整块分配。

## 代码结构

| 文件 | 职责 |
| --- | --- |
| `include/extsort/record.hpp` | 变长记录、稳定序比较、i64 编解码 |
| `include/extsort/block_store.hpp` | 块存储/读写器抽象与两个内置实现 |
| `include/extsort/source_sink.hpp` | 拉取式输入 / 推送式输出接口与适配器 |
| `include/extsort/sorter.hpp` | `ExternalSorter`、`SortConfig`、`SortStats` |
| `src/loser_tree.hpp` | K 路选择树（完整二叉堆锦标赛实现，O(log K) 更新） |
| `src/run_generator.hpp` | Replacement Selection 顺串生成 |
| `src/merger.hpp` | K 路归并、流式聚合、Top-N |
| `src/sorter.cpp` | 多轮受限扇入调度与块生命周期管理 |
| `src/block_store.cpp` | 临时文件 / 内存块存储实现 |
| `src/record_codec.hpp` | 记录分页帧编解码 |
| `src/memory_tracker.hpp` | 引擎内存记账与高水位 |

## 设计说明

- K 路选择树采用完整二叉堆的锦标赛布局（与 Knuth 败者树同属线性 K 路选择树，
  单次更新均为 O(log K)，外部排序的 I/O 复杂度一致），索引算术更易穷举验证；
  `tests/test_loser_tree.cpp` 以两万次随机用例对照暴力最小值并覆盖动态 inf 槽。
- 内存口径统一：帧记录按 `键长+值长+固定开销` 记账，归并读写器按整页记账，
  两者共享同一预算，`SortStats::peak_engine_bytes` 给出观测高水位。
- 中间块用 `BlockGuard` 管理，任何异常或 sink 提前返回都会释放对应块；
  `TempFileBlockStore` 析构时删除整个临时目录，保证零残留。
