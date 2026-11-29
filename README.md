# WriteThread：RocksDB 风格组提交引擎

一个可嵌入的 C++17 组提交实现，无第三方依赖，只依赖标准库与
`Threads::Threads`。它把并发写者聚合为 Write Group，以一次 WAL 写入/刷盘
摊销同步成本，并支持标准提交与 `enable_pipelined_write` 两级流水线。

## 构建

```bash
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build -j
ctest --test-dir build --output-on-failure
```

库目标为 `write_thread`，公共头文件为 `include/write_thread.h`。库与测试均
以 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译。

## 快速使用

```cpp
#include "write_thread.h"

using namespace write_thread;

WriteThreadOptions options;
options.enable_pipelined_write = true;
options.max_write_batch_group_size = 1U << 20;
options.memtable_threads = 4;
options.parallel_memtable_writes = true;

WriteThread engine(
    options,
    [](const WalGroupView& group) {
      // 将 group.batches 写入 WAL；group.sync 为 true 时完成 fsync。
      return Status::Ok();
    },
    [](std::uint64_t first_sequence, const WriteBatch& batch,
       const WriteOptions&) {
      // 此处写入 MemTable。并行 MemTable 模式下必须线程安全。
      return Status::Ok();
    });

WriteBatch batch(/*tag=*/1);
batch.Put("user:1", "alice");
batch.Put("user:1:age", "30");

WriteOptions write_options;
write_options.sync = true;

WriteResult result = engine.Write(batch, write_options);
// result.first_sequence 是该批第一个操作的序列号；
// 两个操作分别使用 first_sequence 与 first_sequence + 1。
```

`SequencePublisher` 默认从序列号 1 开始。构造参数 `initial_sequence` 表示
“初始已发布上界”；`NextSequence()` 返回下一个尚未分配的序列号。

## 并发与原子性

- **无锁入队**：写者通过 CAS 推入侵入式栈。当前 WAL Leader 在消费者侧
  原子摘取整段栈并反转为 FIFO，再按队列顺序组批。
- **严格组批**：`sync`、`disable_wal`、`no_slowdown` 必须完全一致；
  `exclusive_memtable` 批必须独占一组；加入后超过
  `max_write_batch_group_size` 的候选写者被截断到下一组。单个超限批仍可
  单独成组，保证队列前进。
- **WAL Leader 接力**：流水线模式下，当前组完成 WAL 后先为组分配连续序列
  区间并提交 MemTable 任务，然后立即把下一等待者标记为新 WAL Leader。
  下一组的 WAL 与本组 MemTable 可并行执行。
- **并行 MemTable**：组内成员可被不同工作线程并行应用。每组成员完成后递减
  原子计数器，最后一名完成者在所有成员成功后统一调用
  `SequencePublisher::Complete()`。
- **无空洞发布**：即使后一组 MemTable 先完成，`LastPublishedSequence()`
  也只跨越连续完成前缀。读者以该值作为快照上界时，不会看到组内部分写入或
  跨组序列空洞。
- **WAL 全组回滚**：WAL 失败时该组所有成员收到同一个 `Status`
  （相同错误码与消息），不消耗序列号、不调用 MemTable、不推进发布序列。
  后继成功组仍从失败组之前的下一序列号继续。

`WriteGroupInfo` 观察器可用于验证组边界；它在 WAL Leader 上同步调用，
适合记录组大小、属性与批次 tag 等指标。

## 测试覆盖

`tests/write_thread_stress.cpp` 包含：

- `SequencePublisher` 乱序完成与连续前缀发布测试；
- 确定性流水线接力测试：第一组 MemTable 阻塞时第二组 WAL 仍可完成，但其
  序列区间在第一组完成前保持不可见；
- 超限批独占成组与严格字节上限测试；
- 24 个写者触发的 WAL 注入失败，验证全组相同错误、零序列消耗、零
  MemTable 写入，并在故障恢复后从序列号 1 无空洞继续；
- 标准模式与流水线模式各 20 个写线程、70 次混合属性写入，同时运行 4 个
  并发快照读线程；校验全局唯一连续序列号、无重复/空洞、无撕裂批、
  MemTable 记录总数以及全部写完后的最终可见性。

压力测试通过 CTest 设置 120 秒超时；实现另已通过 ThreadSanitizer 与
AddressSanitizer/UBSan 检查。
