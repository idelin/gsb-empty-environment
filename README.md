# vhost_blk: multi-queue virtio-blk scheduler and inflight recovery core

零外部依赖、C++17、header-only 的虚拟化块设备后端核心，覆盖：

- 多队列 `VIRTIO_BLK_T_IN`、`OUT`、`FLUSH`、`DISCARD`、`WRITE_ZEROES` 分发。
- 不相交 LBA 区间并行执行；相交写/截断按全局提交序建立依赖屏障。
- Write-Back 易失写缓存、事务化 `FLUSH` 全局持久屏障、掉电后保留上次已持久化扇区。
- 符合 vhost-user split-virtqueue 布局的共享内存 inflight 表，以及按 `counter`
  顺序的无损、无重复完成恢复。
- `DISCARD`/`WRITE_ZEROES` 对齐、最大段数和 `VIRTIO_BLK_F_RO` 拒写校验。
- 多线程、重叠区间、掉电、逐步骤崩溃注入测试。

## 文件布局

```text
include/vhost_blk.hpp                     # 单头文件入口
include/vhost_blk/common.hpp              # 请求、状态、校验
include/vhost_blk/virtual_block_device.hpp# 多队列调度器
include/vhost_blk/memory_store.hpp        # Write-Back/持久化模拟后端
include/vhost_blk/inflight.hpp            # inflight 共享内存与恢复引擎
include/vhost_blk/vhost_blk.hpp           # 子目录形式的聚合入口
tests/vhost_blk_tests.cpp                 # 故障注入与并发测试
```

## 构建与验证

库接口本身以 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译。

```bash
cmake -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

也可以直接嵌入：

```bash
c++ -std=c++17 -Wall -Wextra -Wconversion -Werror \
    -I/path/to/include -pthread your_source.cpp
```

## 快速使用

```cpp
#include <vhost_blk.hpp>

vhost_blk::BlockLimits limits;
limits.capacity_sectors = 1U << 20;
limits.queue_count = 8;
limits.queue_size = 256;
limits.max_segments = 32;
limits.alignment_sectors = 8;

vhost_blk::DeviceConfig config;
config.limits = limits;
config.worker_threads = 8;             // 0 使用 hardware_concurrency

vhost_blk::VirtualBlockDevice device(config);

vhost_blk::Request read;
read.queue_index = 3;
read.descriptor_index = 7;
read.operation = vhost_blk::Operation::Read;
read.ranges.emplace_back(1000U, 16U);

auto completion = device.submit(std::move(read)).get();
```

`submit()` 在主线程或任意并发线程中调用。全局提交序由调度器线性化点定义。
完成结果通过 `std::future<Completion>` 返回；`submit_and_wait()` 提供同步便捷接口。

生产后端可以把 `DeviceConfig::store` 指向自己的 `BlockStore` 实现。默认
`MemoryBlockStore` 是可测试的 Write-Back 后端，并支持事务化掉电模拟。

## 调度语义

`VirtualBlockDevice` 为每个有效请求分配单调提交序号。任务执行前收集依赖：

- 任意两个区间不相交的请求不建立依赖，可由 worker 池完全并行执行。
- LBA 区间相交且至少一方是写/丢弃/清零时，后提交请求等待所有较早相交请求完成。
- 读与写相交时同样串行化，保证不会观察到撕裂中的重叠写。
- `FLUSH` 等待提交时所有仍在执行的写/丢弃/清零请求以及更早的 `FLUSH`。
- 已完成写的脏页由 Write-Back 缓存负责，`FLUSH` 不依赖某个特定 worker 顺序。

因此，跨队列后发写不会反向覆盖先发写；不相交队列不会因全局锁而退化为串行。

`DeviceStats::max_parallel` 和当前测试中的自定义 `BlockStore` 可用于观测并发度。

## Write-Back 与持久化

`MemoryBlockStore` 使用两层状态：

- 易失层：按扇区的 copy-on-write 指针和脏页集合。
- 持久层：不可变 `DurableImage` 快照，通过原子 shared_ptr 发布。

普通 `OUT` 只更新易失层并立即完成。`FLUSH` 执行：

1. 快照脏页集合。
2. 逐扇区获取写代际并复制到新的不可变镜像。
3. 原子发布新镜像。
4. 仅清除代际未变化的脏页。

掉电时丢弃易失层，但不会回滚或修改已发布的持久镜像。因此：

- 未 `FLUSH` 的脏扇区可以丢失。
- 上次成功 `FLUSH` 之前的任何扇区不会因掉电或新 `FLUSH` 中途失败而损坏。

`set_fault_injection()` 可在任一新镜像发布前/后注入 `SimulatedFault`，测试利用
它在每个阶段模拟崩溃/掉电。

## Vhost-User Inflight

共享内存每队列区域严格匹配 split virtqueue vhost-user 布局：

```text
QueueRegionHeader  16 bytes
  uint64 features; uint16 version; uint16 desc_num;
  uint16 last_inflight_io; uint16 used_idx;
DescStateSplit     16 bytes / descriptor
  uint8 inflight; uint8 padding[5]; uint16 next; uint64 counter;
```

`InflightBuffer::description()` 返回 `VHOST_USER_GET_INFLIGHT_FD` 所需的
`mmap_size/mmap_offset/num_queues/queue_size`。也可以传入已经 mmap 的共享内存，
以 `initialize=false` 重新挂接并自动恢复下一个全局 `counter`。

单个请求应严格按如下顺序落点：

```text
submit / consume avail
  -> InflightBuffer::begin()          // counter + inflight=1
  -> execute request
  -> InflightBuffer::mark_used()      // used batch 链
  -> write used-ring element
  -> publish used-ring idx
  -> InflightBuffer::clear()          // inflight=0
  -> set_used_idx_after_clear()       // 持久化队列 used 进度
```

`InflightRecovery::recover()`：

1. 比较 inflight 区域中的 `used_idx` 与实时 used ring 的 `idx`。
2. 对已发布到 used ring 的批次只清除 inflight，不再执行、不再补写。
3. 对其余 inflight 请求按原 `counter` 升序重放，补写 used element 并发布一次
   used index，然后清除 inflight。

因此任一崩溃点重启后：

- 已对 guest 可见的完成不会被重复上报。
- 已提交未完成的请求不会丢失。
- 已写 used element 但尚未提交 idx 的情况，重放会覆盖同一槽位，guest 仍只看到
  一次完成。

`UsedRingAccess` 是接入真实 split vring 的抽象；`MemoryUsedRing` 为测试/仿真实现。

## 校验规则

- `queue_index < queue_count`，`descriptor_index < queue_size`。
- 所有范围非空且不越过 `capacity_sectors`。
- `DISCARD`/`WRITE_ZEROES` 的起始扇区与扇区数都按 `alignment_sectors` 对齐。
- 段数不超过 `max_segments`；读、写请求要求一个连续数据段。
- 写 payload 必须恰好为 `count * 512` 字节。
- `WRITE_ZEROES` 仅接受 `VIRTIO_BLK_WRITE_ZEROES_FLAG_UNMAP`。
- `read_only=true` 时拒绝 `OUT`、`DISCARD`、`WRITE_ZEROES`；读和 `FLUSH` 保留。

## 测试覆盖

`ctest` 运行十组测试，包含：

- 8 个不相交请求同时进入执行回调（峰值并发 8）。
- 跨队列相交写被屏障，相交读也不能越过在途写；不相交访问可并行。
- 100 个并发重叠写结束后，最终扇区必须来自最后提交的写。
- 4 个提交线程各自并发提交重叠写，跨线程提交路径无数据竞争且最终值正确。
- Write-Back 未刷数据掉电丢失，已 `FLUSH` 数据保留。
- 新 `FLUSH` 在五个阶段注入故障，旧持久数据始终完整。
- `DISCARD`/`WRITE_ZEROES` 对齐、段数、掉电后持久性。
- inflight 布局/偏移、共享内存重挂接、counter 恢复。
- 2 队列、6 请求、7 个生命周期阶段、每个请求作为崩溃点：检查零丢失、used ring
  仅一次完成、重放 counter 有序。

ASan/UBSan 与 TSan 下测试均通过（TSan 运行时关闭其自身的死锁检测器，以免测试中
大量注入锁触发 TSan 固定容量内部表上限）。
