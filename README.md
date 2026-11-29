# BW-Tree In-Memory Index

一个零外部依赖、C++17、可嵌入的内存索引实现。核心接口全部位于
`include/bw/`，只有 Epoch-Based Reclamation 的非模板实现需要编译
`src/epoch_manager.cpp`。

## 组件

- `bw::MappingTable<NodeT>`：固定容量、`std::atomic<NodeT*>` 槽位数组，
  支持无锁 PID 分配、发布、加载和 CAS 替换。
- `bw::DeltaBase` 与全部 Delta：`InsertDelta`、`UpdateDelta`、
  `DeleteDelta`、`SplitDelta`、`IndexTermDelta`、
  `IndexTermDeleteDelta`、`RemoveNodeDelta`、`MergeDelta`。
- `bw::Node`：不可变基础页 + CAS 前置 Delta 链，带仅写者使用的节点级
  协调门；读路径不获取该门。
- `bw::EpochManager`：线程安全 EBR。对象退役后进入延迟回收队列，只有
  所有可能观察到旧对象的 Guard 都退出后才析构。
- `bw::BwTree<Key, Value, Compare>`：点查、插入/更新、删除、包含边界
  的范围扫描、Consolidation、两阶段分裂、协同帮助、叶节点合并。

## 使用

```cpp
#include "bw/bw_tree.hpp"

bw::BwTree<std::uint64_t, std::uint64_t> index;
index.insert(42, 100);

if (auto value = index.find(42)) {
    // *value == 100
}

const auto page = index.scan(10, 50);  // inclusive [10, 50]
index.erase(42);
```

可调参数通过 `BwTree::Options` 提供：

```cpp
bw::BwTree<int, int>::Options options;
options.max_mapping_entries = 1U << 20U;
options.leaf_fanout = 64;
options.internal_fanout = 32;
options.delta_threshold = 8;
options.epoch_slots = 256;

bw::BwTree<int, int> index(options);
```

`BwTree::live_node_count()`、`live_delta_count()` 与析构计数可用于精确
断言对象生命周期；`stats()` 返回分裂、合并、重整、协同帮助和待回收
对象数量。

## 并发与回收设计

1. 所有树操作先进入 `EpochManager::Guard`，再从 Mapping Table 读取节点。
2. 普通写操作在节点共享模式下以 CAS 前置不可变 Delta；读操作直接遍历
   Delta 链，不持有节点写门。
3. 分裂第一阶段发布右侧 PID 和 `SplitDelta`，第二阶段把
   `IndexTermDelta` 安装到父节点。遍历线程遇到尚未链接的 Split 会执行
   Cooperative Helping；父节点上的 PID 去重保证索引项只安装一次。
4. 合并链路为 `RemoveNodeDelta` -> 父节点
   `IndexTermDeleteDelta` -> 左兄弟 `MergeDelta`，必要时重整左兄弟以
   清除指向已删除右兄弟的旧 Split 重定向。
5. Consolidation 在节点独占模式下生成新基础页，并 CAS 替换 Mapping
   Table 槽位。旧 Node、基础页与 Delta 链只通过 EBR 延迟析构。
6. Mapping Table、Delta 发布、EBR 状态和统计计数均使用原子操作；
   SMO 仅串行化罕见的结构修改；普通 Delta 写入和遍历不持有 SMO，
   只有遍历线程主动帮助尚未完成的 Split 时会短暂参与该结构提交。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBUILD_TESTING=ON
cmake --build build -j
ctest --test-dir build --output-on-failure
```

目标以 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译。测试包含：

- EBR 活跃 Guard 阻止回收、全部 Guard 退出后 100% 回收；
- Mapping Table 的 PID 分配、安装、CAS 与清理；
- 单线程插入/更新/删除/范围扫描和引用 `std::map` 对比；
- 8 线程并发插入、删除、分裂、合并、Consolidation、协同帮助、
  点查和范围扫描；
- 结束后键值集合与有序参考映射完全一致，Node 与 Delta 存活计数回到
  基线。
