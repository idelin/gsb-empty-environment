# cowfs

`cowfs` 是一个零外部依赖、header-only 的 C++17 写时复制 B 树存储层，用于演示和嵌入
Btrfs 风格的 shadow paging、共享子树快照、两阶段提交与掉电恢复。

公共接口只有 `include/cowfs/cowfs.hpp`，不依赖操作系统 API 或第三方库。固定大小的
块设备通过 `cowfs::BlockDevice` 抽象；仓库内提供带故障注入能力的
`cowfs::MemoryBlockDevice`。

## 构建与测试

```sh
cmake -S . -B build -DCOWFS_BUILD_TESTS=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

测试目标以 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译。也可以直接把
`include/` 加入头文件搜索路径后使用。

## 快速使用

```cpp
#include <cowfs/cowfs.hpp>

auto device = std::make_shared<cowfs::MemoryBlockDevice>(4096U, 4096U);
auto created = cowfs::CowFilesystem::format(device);
auto fs = std::move(created.value());

auto tx = fs->begin_transaction();       // tx generation
fs->put(7U, 700U);
fs->put(9U, 900U);
fs->commit();                            // data flush + superblock switch

auto snapshot = fs->create_snapshot();   // O(1): root refcount + superblock entry

fs->insert(7U, 701U);                    // standalone transaction
auto old = fs->get_snapshot(snapshot.value(), 7U); // 700
auto current = fs->get(7U);              // 701

auto report = fs->audit();
if (!report.ok() || !report.value().ok) {
  // 全盘引用计数或空闲位图不守恒
}
```

`put`/`erase` 只能出现在显式事务中；`insert` 是自动开启并提交事务的便捷接口。
读写接口均返回 `Result<T>`/`Status`，错误码包含 `CORRUPT_BLOCK`、`NO_SPACE`、
`NOT_FOUND` 等。`audit()` 要求当前没有未结束事务。

## 磁盘格式

块 0 和块 1 是两个交替提交的超级块槽位，其他数据块从块 2 开始分配。

节点块：

| 区域 | 内容 |
| --- | --- |
| `0..31` | 魔数 `COWN`、版本、`generation`、`level`、`nritems`、块大小 |
| `32..` | 24 字节槽位：`key:u64`、`value/child:u64`、`child_generation:u64` |
| 末尾 4 字节 | 整个块（校验字段之前）的 Castagnoli CRC32C，小端存储 |

叶节点 `level == 0`，槽位中 `value` 是用户值；内部节点的 `value` 是子块物理号，
`child_generation` 是该子块读取时要求的精确代际号。每次节点读取都会先校验整块
CRC32C，再拒绝代际号不匹配的块，两者均返回 `CORRUPT_BLOCK`。

公共 `cowfs::Node::serialize/deserialize` 可用于独立验证节点二进制格式。

## COW 与引用计数

- 事务开始时分配单调递增的 `tx_gen`。
- 路径上任何 `node.generation < tx_gen` 的节点，或当前事务内仍被共享的节点，都会
  分配新物理块；旧路径块进入延迟释放队列。
- 同一事务再次修改 `generation == tx_gen` 且引用计数为 1 的独占块时原地更新，避免
  重复分配。
- 内部节点复制时先保留所有子块引用，再替换实际修改的子指针，保证引用计数守恒。
- 提交前不真正释放旧块；提交切换根后从所有已提交根（主根和所有快照）重建可达集合，
  不可达块才回到空闲位图。
- `create_snapshot()` 只递增根块引用计数并追加超级块快照目录项，不遍历子树。
- 快照可写：`begin_snapshot_transaction(id)` 对指定快照执行相同的 COW 路径。

## 两阶段提交与掉电恢复

1. `prepare()`：将所有数据页刷入设备，但不触碰超级块。
2. `commit()`：将新根、新代际号和快照目录编码到备用超级块槽位，校验 CRC 后落盘。

`open(device)`/`recover(device)` 会校验两个超级块槽位，选择代际号最大的有效槽位。若在
`prepare()` 后、`commit()` 前掉电，重新 `open` 会回到旧超级块；未提交的新物理块
因为不可达而由恢复流程重新标记为空闲。空闲位图和每个块的物理引用计数均从已提交根
重新构建，因此掉电后不会泄漏块或保留悬空引用。

```cpp
fs->begin_transaction();
fs->put(1U, 999U);
fs->prepare();                  // 模拟此点掉电
auto recovered = cowfs::CowFilesystem::open(device);
// recovered->get(1U) 仍返回上一代已提交值
```

## 测试覆盖

`tests/test_cowfs.cpp` 覆盖：

- CRC32C 已知向量、节点序列化/反序列化、单比特翻转拒绝；
- 有效 CRC 但错误代际号的 `CORRUPT_BLOCK` 拒绝；
- B+ 树拆分、根增高、事务内重复 COW 复用；
- 多代可写快照独立修改及旧快照完整读取；
- `prepare()` 后掉电回退、空闲位图恢复；
- 提交后全盘引用计数、可达块集合与空闲位图守恒；
- 删除、根收缩、快照隔离及 reopen 后的一致性。

当前实现为单写者模型，键和值均为 `u64`，同时存在的快照上限为 64 个。
