超低延迟交易撮合与日志管线采用 LMAX Disruptor 架构替代传统阻塞队列，通过预分配 2 的幂大小环形槽位、缓存行填充防伪共享（False Sharing）以及基于 `SequenceBarrier` 的 DAG 消费依赖实现高吞吐并发处理。请使用 C++17 实现一套可嵌入高频处理引擎的 Disruptor 库（仅使用 C++ 标准库原子与线程原语，`-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警）。核心实现须涵盖：1）缓存行对齐（`alignas(64)`）的原子 `Sequence` 计数器与支持单生产者（SingleProducerSequencer）和多生产者（MultiProducerSequencer）两种发布器：多生产者必须使用独立的 `availableBuffer` 槽位轮次标记数组（记录 `seq >> indexShift`）配合 `std::memory_order_release/acquire` 解决并发申请槽位后乱序提交的可见性空洞问题，消费者只能连续推进至最大连续已发布序号 `GetHighestPublishedSequence`；2）支持有界环形缓冲反压防覆写（发布前检查不得追上全部最慢门控 Gating Sequences，同时支持非阻塞 `TryNext(n)` 与批量发布 `Next(n)`/`Publish(lo, hi)`）；3）`SequenceBarrier` 依赖组合：支持串联流水线（P -> C1 -> C2）与菱形并发拓扑（P -> {C1, C2} -> C3，其中 C3 的屏障同时跟踪 `min(C1, C2)`），并支持动态增删 Gating Consumer 与安全关闭唤醒（Alert 机制中断等待）。测试须在多线程高竞争下验证多生产者乱序提交无空洞、菱形拓扑严格顺序依赖与无丢失无重复。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

## 结构

- `include/disruptor/sequence.hpp` — `alignas(64)` 缓存行对齐原子 `Sequence`，防伪共享。
- `include/disruptor/sequencer.hpp` — `SingleProducerSequencer` / `MultiProducerSequencer`（`availableBuffer` 轮次标记 + release/acquire，`GetHighestPublishedSequence` 连续推进），`Next(n)` / `TryNext(n)` / `Publish(lo, hi)`，Gating Sequences 动态增删。
- `include/disruptor/sequence_barrier.hpp` — `SequenceBarrier` + `FixedSequenceGroup`（`min(deps)`），Alert 中断。
- `include/disruptor/wait_strategy.hpp` — `BlockingWaitStrategy` / `YieldingWaitStrategy`。
- `include/disruptor/event_processor.hpp` — `BatchEventProcessor` 批量消费循环。
- `include/disruptor/disruptor.hpp` — DSL：`HandleEventsWith(...)` / `.Then(...)` 组装流水线与菱形拓扑，`Start()` / `Shutdown()`。
- `tests/disruptor_tests.cpp` — 多生产者无空洞无重复、流水线/菱形顺序、反压与动态 Gating、Alert 关闭等 7 组测试。

## 用法示例

```cpp
disruptor::Disruptor<Event> disruptor(1024, disruptor::ProducerType::kMulti);
auto fanOut = disruptor.HandleEventsWith(handler1, handler2); // P -> {C1, C2}
fanOut.Then(handler3);                                        // {C1, C2} -> C3
disruptor.Start();

auto& ring = disruptor.GetRingBuffer();
ring.PublishEvent([](Event& e, std::int64_t seq) { /* fill */ });

disruptor.Shutdown();
```
