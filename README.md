# mergetree — 零依赖 C++17 MergeTree 部件 / 折叠 / Mutation 库

仅依赖 C++17 标准库的可嵌入头文件库，复刻 ClickHouse MergeTree 家族最易出错的
部件管理、引擎合并语义与异步 Mutation 投影。

## 构建与测试

```bash
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

测试目标以 `-Wall -Wextra -Wconversion -Wsign-conversion -Werror` 编译，零告警。

## 模块

- `include/mergetree/value.hh`：`NULL/Int64/Double/String` 标量值、全序比较、排序键元组比较。
- `include/mergetree/schema.hh`：列布局与排序键（稀疏主键）列定义。
- `include/mergetree/row.hh`：行数据，含 `origin_block`（初始写入 block）与 `write_seq`（全局写入序号）。
- `include/mergetree/data_part.hh`：不可变部件、`min_max_level[_mutVer]` 命名、稀疏主键索引与区间裁剪。
- `include/mergetree/mutation.hh`：异步 `DELETE/UPDATE` 队列条目与按行投影。
- `include/mergetree/engine.hh`：Replacing 与 VersionedCollapsing 两种合并语义。
- `include/mergetree/table.hh`：block 分配器、原子部件目录、快照读写、查询投影与后台合并。

## 关键语义

### 部件与稀疏主键

- 每次 `insert` 分配一个全局单调 `block_number`，生成 `level=0` 部件，命名为
  `block_block_0`；合并部件命名为 `minBlock_maxBlock_level`，物化过 Mutation 时追加
  `_mutationVersion`。
- 部件按 `index_granularity` 行抽样一个排序键构建 Sparse Primary Index。
  查询用采样键定位起止 Granule，再在候选 Granule 内做行级边界/谓词过滤，
  `ScanStats` 暴露实际扫描的 Granule 数与行数，可直接验证裁剪正确性。

### ReplacingMergeTree(ver, is_deleted)

- 同排序键保留最大 `ver`；`ver` 相同时由全局 `write_seq` 保证后写入部件的行胜出。
- 胜出行 `is_deleted=1` 时整键清除；普通读保留物理行，`FINAL` 读与后台合并执行清除。

### VersionedCollapsingMergeTree(sign, version)

- 行按 `(sorting_key, version)` 排序，每个 `(key, version)` 组独立用堆栈处理。
- 同组内 `+1/-1` 互为相反数即弹出抵消，`-1` 先于 `+1` 的乱序到达同样抵消。
- 不同 `version` 属于不同组，绝不错误抵消；未配对行全部保留。

### 异步 Mutation

- `enqueue_delete/enqueue_update` 只入队并分配全局递增 `mutation_version`，不重写历史部件。
- 查询路径对每个未物化部件按 `mutation_version` 升序即时投影；适用性以每行的
  `origin_block` 判定：仅 `origin_block < mutation_version` 的历史行被投影，
  Mutation 之后写入的新行（`origin_block >= mutation_version`）一律屏蔽。
- 已物化部件（`part.mutation_version >= mutation.version`）跳过对应 Mutation。
- `UPDATE` 禁止改排序键列；后台合并把适用 Mutation 固化进新部件并写入部件版本号。

### FINAL 读与原子提交

- 普通读只做 Mutation 投影，不跨部件去重/折叠；`FINAL` 读额外执行引擎合并。
- `Snapshot` 抓取部件目录共享指针与 Mutation 日志副本；后台合并先在本地构建新目录，
  再整体 `swap` 提交，已持有快照的并发查询继续读旧部件集。

## 最小用例

```cpp
#include "mergetree/table.hh"
using namespace mergetree;

Schema schema({{"id", ColumnType::Int64},
               {"ver", ColumnType::Int64},
               {"is_deleted", ColumnType::Int64},
               {"val", ColumnType::String}},
              {0});
Table table(std::move(schema), EngineConfig::replacing(1, 2), 8192);

table.insert({Row(std::vector<Value>{1, 1, 0, std::string("a")})});
table.enqueue_delete([](const Row& row) {
    return row[0].as_int64() == 1;
});
table.insert({Row(std::vector<Value>{1, 2, 0, std::string("b")})});

SelectOptions options;
options.final = true;
SelectResult result = table.select(options);  // 新行保留，历史行被投影删除
table.merge_parts();                          // 后台物化并原子提交
```
