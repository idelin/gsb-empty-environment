# vagg — 内存受限向量化哈希聚合与递归溢写库

`vagg` 是一个零外部依赖、可嵌入的 C++17 列式聚合库，面向 DuckDB / Velox
风格的向量化分析引擎。它在一个严格按字节计量的 `MemoryPool` 下执行高基数
`GROUP BY`，当哈希表无法继续增长时无缝切换到基数分区溢写；若单个溢写分区
仍然超限，则自动使用哈希值的下一段比特位递归再分区，直到每个分区都能装入
内存预算。

## 特性

- 列式 `DataChunk` / `Vector`：`BIGINT`、`DOUBLE`、`VARCHAR`，带 SQL NULL
  位图；字符串使用偏移 + 连续字节存储。
- 严格受 `MemoryPool` 硬上限约束的开放寻址哈希表；每个槽位预存 64 位哈希
  指纹、键区偏移/长度和局部聚合累加器。
- 基数分区溢写：按第 `level` 层 Radix 位把局部聚合状态序列化到
  `SpillStore` 的对应分区并释放哈希表。
- 递归再分区：重聚合时若某分区加载后仍触顶，自动使用 `level + 1` 位的下一段
  哈希递归拆分；支持可配置 `radix_bits`（含 64 不能被 radix 整除时的末段
  部分比特）。
- 极端哈希碰撞保护：若某分区内所有键的 64 位哈希完全相同，Radix 位无法拆分，
  自动切换到基于完整键字节和层级种子的二次哈希进行路由。
- 两阶段 `Update` / `Combine`：支持 `COUNT(*)`、`COUNT(col)`、`SUM`、`MIN`、
  `MAX`、`AVG(sum,count)`、`COUNT(DISTINCT)` 的部分聚合合并。
- `HAVING` 过滤与流式输出批迭代：结果按分区逐个加载，不把整个结果集物化到
  内存。
- 两种内置 `SpillStore`：`MemorySpillStore`（确定性测试）和
  `FileSpillStore`（私有临时目录、析构自动清理、TMPDIR 感知）。
- 完整的统计信息：`hasSpilled()`、`spillFlushCount()`、`spilledBytes()`、
  `maxRecursionDepth()`、`MemoryPool::peak()`。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/vagg_demo
```

库目标为 `vagg`（别名 `vagg::vagg`），编译选项为
`-std=c++17 -Wall -Wextra -Wconversion -Werror`，当前源码零告警。
`ctest` 覆盖 12 个独立测试，`vagg_demo` 演示“全内存基线 vs 1/8 内存预算”
的逐键一致性校验。

安装后可直接用 CMake 包发现：

```bash
cmake --install build --prefix /opt/vagg
```

```cmake
find_package(vagg CONFIG REQUIRED)
target_link_libraries(your_engine PRIVATE vagg::vagg)
```

## 快速开始

```cpp
#include "vagg/vagg.h"

using namespace vagg;

MemoryPool pool(8 << 20);          // 8 MiB hard limit
FileSpillStore store;              // or MemorySpillStore

DataChunk chunk;
auto& key    = chunk.addColumn(Type::Int64);
auto& amount = chunk.addColumn(Type::Int64);
auto& name   = chunk.addColumn(Type::String);

key.appendInt64(1);    amount.appendInt64(10);  name.appendString("a");
key.appendNull();      amount.appendNull();     name.appendString("b");
key.appendInt64(1);    amount.appendInt64(15);  name.appendString("a");

AggregationOptions options;
options.radix_bits = 6;
options.output_batch_size = 1024;

Aggregator agg(pool, store, /*group keys*/ {0},
               {AggSpec::countStar(), AggSpec::sum(1),
                AggSpec::countDistinct(2), AggSpec::avg(1)},
               options);
agg.update(chunk);

auto result = agg.finalize();
DataChunk batch;
while (result->next(batch)) {
  // batch columns: key, count(*), sum, count(distinct), avg
}

// Convenience materialisation for tests / small results:
auto rows = result->collectAll();
```

## API 摘要

### `DataChunk` / `Vector`

- `addColumn(Type)` 追加列并返回稳定引用（内部使用 `std::deque`）。
- `appendInt64`、`appendDouble`、`appendString`、`appendNull`、`setNull`。
- `isNull(row)` / `isValid(row)`、`getInt64`、`getDouble`、`getString`。
- `clearRows()` 保留 schema，`clear()` 移除全部列。

### `MemoryPool`

- 构造时给定硬上限 `MemoryPool(limit_bytes)`。
- `allocate(bytes, alignment)` 在分配前检查硬上限；超限抛出
  `MemoryLimitExceeded`，不会发生越界分配。
- `used()`、`peak()`、`limit()`、`remaining()`、`canAllocate()`。
- `PoolAllocator<T>` 可直接用于 STL 容器。

### `SpillStore`

```cpp
class SpillStore {
  virtual uint32_t createPartition() = 0;
  virtual void appendRecord(uint32_t partition, const void* data, size_t size) = 0;
  virtual std::unique_ptr<SpillReader> openPartition(uint32_t partition) = 0;
  virtual void dropPartition(uint32_t partition) = 0;
  virtual uint64_t bytesWritten() const = 0;
  virtual size_t recordCount(uint32_t partition) const = 0;
  virtual size_t partitionCount() const = 0;
};
```

`FileSpillStore` 默认在 `TMPDIR` 下创建唯一目录；也可传入专用目录。析构时关闭
所有句柄并删除该目录。写句柄有 LRU 上限，避免递归分区时耗尽文件描述符。

### `AggSpec` / `AggregationOptions`

```cpp
AggSpec::countStar();
AggSpec::count(col);
AggSpec::sum(col);
AggSpec::min(col);      // numeric or string
AggSpec::max(col);      // numeric or string
AggSpec::avg(col);
AggSpec::countDistinct(col);
```

```cpp
struct AggregationOptions {
  uint32_t radix_bits = 6;        // 1..16
  size_t output_batch_size = 1024;
  uint32_t max_recursion_depth = 64;
  uint64_t hash_seed = ...;
  std::function<uint64_t(const uint8_t*, size_t)> hash_override; // test hook
  bool enable_spilling = true;
};
```

### `HavingSpec`

```cpp
struct HavingSpec {
  size_t aggregate_index;
  CompareOp op;      // Eq, Ne, Lt, Le, Gt, Ge
  double value;
  bool value_is_null;
};
```

`HAVING` 在最终合并完成后、写出结果行之前求值，不会错误地过滤掉“分部聚合后
才达到阈值”的组。

### `Aggregator` / `AggregationResult`

- `update(const DataChunk&)`：消费一个向量批。
- `combine(Aggregator& other)`：合并另一个部分聚合；会使用目标聚合器的哈希
  函数重新计算键哈希，因此即使两侧 `hash_seed` 不同也能正确合并。
- `finalize()`：一次性返回拉取式 `AggregationResult`。
- `result->next(DataChunk&)`：按 `output_batch_size` 输出一批；返回 `false`
  表示耗尽。
- `collectAll()`：便于测试的物化接口。

## 内存与溢写算法

### 哈希表

每个槽位包含：

```cpp
struct TableEntry {
  uint64_t hash;       // full 64-bit fingerprint
  uint32_t key_offset; // into key arena
  uint32_t key_length;
};
```

控制字节数组、Entry 数组、累加器数组和键 arena 全部通过 `PoolAllocator`
从 `MemoryPool` 分配。负载因子达到 0.5 时尝试翻倍；任何数组或键 arena 的
分配失败都返回 `NeedMemory`，由上层立即执行分区刷盘，绝不会先越过硬上限。

### 分区与递归

- 输入阶段：表满 -> 按 `level = 0` 的高 `radix_bits` 位写入根分区，释放表，
  继续消费输入并反复局部预聚合 / 刷盘。
- 重聚合阶段：逐分区读回记录并 `Combine`。若某分区加载后仍超限：
  1. 把当前已合并状态按 `level` 位拆到子分区；
  2. 继续读取该父分区剩余记录，反复刷到同一组子分区；
  3. 父分区读完后递归处理 `level + 1` 的子分区。
- 64 位用尽后自动进入 fallback；若分区内哈希全部相同（完整 64 位碰撞），
  也立即进入 fallback，用 `hash(key bytes, seed ^ level)` 继续拆分。
- 深度超过 `max_recursion_depth` 时抛出 `ResourceExhausted`，而不是死循环
  或 OOM。

### 两阶段合并

`COUNT` / `SUM` / `MIN` / `MAX` / `AVG(sum,count)` 都是可结合的部分状态：

- `COUNT`：相加；
- `SUM`：相加；
- `MIN`/`MAX`：按类型比较；
- `AVG`：累加 `sum` 与 `count`，输出时相除；
- `COUNT(DISTINCT)`：按组维护开放寻址去重集合，溢写时序列化集合内容，合并
  时做集合并。

## NULL 语义

- 分组键中的 SQL NULL 使用统一标签编码：所有 NULL 键归入同一组。
- 复合键逐列编码，NULL 与空字符串、`0`、`-0.0` 均不混淆。
- `COUNT(*)` 统计所有行；`COUNT(col)` 只统计非 NULL 值。
- `SUM` / `AVG` / `MIN` / `MAX` 忽略 NULL 值。
- 全 NULL 值组的 `SUM`/`AVG`/`MIN`/`MAX` 输出 SQL NULL；`COUNT` 输出 0；
  `COUNT(DISTINCT)` 输出 0。
- `-0.0` 与 `+0.0` 归一化为同一键；NaN 归一化为统一位模式。

## 聚合输出类型

| 聚合 | 输出类型 |
|---|---|
| `COUNT(*)`, `COUNT(col)`, `COUNT(DISTINCT col)` | `BIGINT` |
| `SUM(int col)` / `MIN(int col)` / `MAX(int col)` | `BIGINT` |
| `SUM(double col)` / `MIN(double col)` / `MAX(double col)` | `DOUBLE` |
| `AVG(col)` | `DOUBLE` |
| `MIN(string col)` / `MAX(string col)` | `VARCHAR` |

## 保证与统计

- `MemoryPool::peak() <= MemoryPool::limit()` 在任意时刻成立；超限路径只会
  返回失败并触发溢写/明确异常。
- `MemoryPool` 计量哈希表数组、键 arena、去重集合和字符串聚合缓冲区；序列化
  记录缓冲与 `SpillStore` 数据属于外部 I/O 工作集，不计入该池。
- 库为单线程设计；同一个 `Aggregator` / `MemoryPool` / `SpillStore` 不应被
  多个线程并发访问。
- 溢写数据不占用 `MemoryPool`；`SpillStore` 可以选择内存或磁盘实现。
- 与全内存基线逐键一致；测试对 `BIGINT` 精确比较，对 `DOUBLE` 使用相对
  1e-9 容差（浮点求和顺序可能不同）。
- 所有池分配在 `Aggregator` / `AggregationResult` 析构后归零。

## 边界说明

`COUNT(DISTINCT)` 的单组去重集合与组表一起溢写、合并。若 **单个组** 的去重
集合本身在硬上限内都无法容纳，库会抛出明确的 `ResourceExhausted`，而不会
OOM 或破坏内存；普通多组高基数 DISTINCT 会正常多轮溢写并精确合并。分组键
倾斜、哈希全碰撞、Radix 分区超限等情况均通过递归再分区 / 二次哈希继续处理。

## 目录结构

```text
include/vagg/
  memory_pool.h      # MemoryPool, PoolAllocator, MemoryLimitExceeded
  data_chunk.h       # Type, Vector, DataChunk
  spill_store.h      # SpillStore, SpillReader, Memory/File stores
  aggregation.h      # AggSpec, Aggregator, AggregationResult, HAVING
  vagg.h             # umbrella header + aliases
  aggregator.h ...   # compatibility include aliases
src/
  memory_pool.cpp
  data_chunk.cpp
  spill_store.cpp
  aggregation.cpp    # hash table, distinct sets, radix spilling, recursion
tests/               # 12 CTest cases, including 1/8-budget and skew recursion
examples/demo.cpp
cmake/vaggConfig.cmake.in
```

## 测试矩阵

- `test_memory_pool`：字节计量、峰值、硬上限、对齐、STL 分配器。
- `test_data_chunk`：NULL 位图、字符串偏移、类型检查、清空/复制。
- `test_spill_store`：内存/文件两种 store 的记录往返、计数、删除、清理。
- `test_spill_roundtrip`：预算 = 全内存峰值的 1/8，多轮溢写，逐键一致。
- `test_null_and_strings`：复合字符串/NULL 键、字符串 MIN/MAX、DISTINCT。
- `test_null_edges`：NULL 键同组、全 NULL 值组、无分组键全表聚合。
- `test_skew_recursion`：单分区极端倾斜触发多级递归；全哈希 0 碰撞 fallback。
- `test_having_batches`：溢写后 HAVING、7 行输出批迭代。
- `test_two_phase`：内存/溢写两阶段 Combine；不同 hash seed 合并。
- `test_output_edges`：仅分组键、空输入、输出 schema 复用、非法规格。
- `test_radix_variants`：radix = 1/2/4/6/8/10，含末段部分比特。
- `test_memory_accounting`：析构后 `MemoryPool::used() == 0`。
