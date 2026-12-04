传统基于全局哈希表的数据库缓冲池在高频内存命中路径上存在显著锁争用与哈希查找开销，LeanStore 因此提出指针混洗（Pointer Swizzling）配合冷却阶段（Cooling Stage）设计：将热点父节点指向子页的 64 位页面 ID 直接原地改写为带标记位的裸内存指针（Swizzled Pointer），仅在驱逐前将冷页转入冷却队列解除混洗（Unswizzle）。请用 C++17 实现可嵌入存储引擎的 LeanStore 缓冲池与指针混洗管理库（无第三方依赖，`-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警）。核心实现须涵盖：1）64 位标签指针封装：最高位 `0` 表示已混洗内存页帧指针（Hot/Cool），最高位 `1` 表示未混洗磁盘逻辑页号 `PID`；每个内存页帧维护状态（`HOT`、`COOL`、`EVICTED`）、`parent_slot` 反向指针引用、脏标记与页面版本锁；2）零哈希表热路径访问：通过父槽位直接解引用 `HOT` 子页；若命中处于 `COOL` 状态的页，则立刻将其从冷却 FIFO 队列摘除重新提升为 `HOT`；若命中未混洗 `PID`，则从模拟磁盘加载入缓冲帧并原子将父槽位混洗为内存指针；3）两阶段冷却驱逐协议：当空闲帧低于水位时，后台随机抽样 `HOT` 叶子页（严格遵守不变量——绝不可驱逐仍持有已混洗子指针的父页，即父页必须先于驱逐等待其全部子页解除混洗）将其移入 `COOL` FIFO 队列并保持父指针暂不解绑；当页到达 `COOL` 队列头部且未再次命中时，原子将其父槽位还原回原始 `PID`（Unswizzle）、若是脏页则刷回模拟磁盘并释放帧。测试须在多叉树工作负载下验证父子混洗不变量、热页冷却复活、脏页无损落盘与高淘汰率下零悬空指针。

## 实现说明

本仓库提供无第三方依赖的 C++17 实现，核心代码位于 `include/leanstore/` 与 `src/`：

- `include/leanstore/types.hpp`：`TaggedPointer` 与原子 `SwizzleSlot`，使用最高位区分裸帧指针和逻辑 `PID`。
- `include/leanstore/page_frame.hpp`：`PageState`（`HOT`/`COOL`/`EVICTED`）、`PageVersionLock`、`PageFrame` 反向引用/脏标记/钉计数，以及 RAII `PageHandle`。
- `include/leanstore/disk.hpp`：线程安全的内存模拟磁盘，按固定 4096 字节页保存 `PID` 镜像。
- `include/leanstore/buffer_pool.hpp` 与 `src/buffer_pool.cpp`：固定帧池、无哈希表热路径解析、`COOL` FIFO 复活、随机冷却抽样、父页混洗子指针计数闸门、CAS Unswizzle、脏页回写和帧回收。
- `include/leanstore/multiway_tree.hpp`：可配置扇出的多叉树、页面编解码器和随机查找/更新负载；编解码时会把运行期混洗指针转换回持久化 `PID`。
- `include/leanstore/background_maintenance.hpp`：可选后台维护线程，周期执行水位冷却与冷却队头驱逐。
- `tests/test_leanstore.cpp`：标签布局、冷却复活、父页不变量、脏页落盘、512 键高淘汰工作负载和后台线程测试。

热路径只执行父槽位原子加载、标签判断和 `PageFrame` 直接解引用；`PID` 未混洗路径才分配帧、读取模拟磁盘并通过 CAS 原子改写父槽位。冷却中的页面仍保留父槽位混洗指针；再次访问时在池锁内从 `std::list` FIFO 摘除并提升为 `HOT`。驱逐队头时先等待页面锁，再 CAS 还原父槽位、递减父帧的混洗子指针计数、回写脏页，最后重置并归还帧。

## 构建与测试

使用 CMake：

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

也可以直接使用题目要求的严格选项编译测试：

```bash
g++ -std=c++17 -Wall -Wextra -Wconversion -Werror -pthread \
  -Iinclude src/buffer_pool.cpp tests/test_leanstore.cpp \
  -o leanstore_tests
./leanstore_tests
```

当前测试包含 3000 次随机多叉树操作；一次典型 Release 运行会产生约 2900 次 `PID` 加载/混洗、约 2876 次驱逐和约 1458 次脏页刷盘，并在每轮及最终遍历后校验全部父子边、反向引用、冷却队列和 `PID`/指针一致性。已额外用 AddressSanitizer、UndefinedBehaviorSanitizer、ThreadSanitizer 及 50 轮普通重复运行验证。

## 嵌入示例

```cpp
#include "leanstore/multiway_tree.hpp"

leanstore::SimulatedDisk disk;
leanstore::BufferPoolConfig config;
config.frame_count = 24;
config.low_free_watermark = 6;

leanstore::BufferPool pool(disk, config);
leanstore::tree::MultiwayTree<8> tree(disk, pool, /*key_count=*/512);

auto value = tree.lookup(42);
tree.update(42, 0xDEADBEEFULL);

leanstore::Random rng(1);
const leanstore::PagePredicate leaf_only = [](const leanstore::PageFrame& frame) {
  return leanstore::tree::MultiwayTree<8>::isLeafFrame(frame);
};
pool.maintenanceCycle(rng, leaf_only, /*cool_samples=*/3, /*evict_heads=*/1);
```
