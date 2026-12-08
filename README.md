# microdag

纯标准库 C++20 细粒度微任务依赖 DAG 运行时与 CMake 工程。目标场景是异步模型推理图执行器、并发编译调度宿主中的百万级、数百纳秒任务，以及前驱依赖计数触发、执行期动态派生、工作窃取负载均衡和安全排空关闭。

## 核心能力

- C++20 标准库实现，仅依赖线程、原子、信号量、互斥、条件变量和容器；CMake 自动链接 `Threads`。
- `Scheduler::submit(callable, dependencies)` 建立带前驱计数的 DAG；`TaskContext::spawn` 支持任务执行期间动态派生子任务。
- 固定大小块槽位池保存 `TaskSlot` 与 `EdgeSlot`，小调用对象内联在槽位中；完成后的槽位进入每 worker tagged 无锁回收栈并优先复用，热路径没有逐任务堆分配。
- 每个 worker 拥有 Chase–Lev 双端队列；owner 本地 LIFO 弹出，空闲 worker 从其他队列窃取，外部提交和队列溢出进入 tagged 全局就绪栈。
- 单后继依赖使用内联延续快路径，避免深链上的逐跳队列 CAS；多后继中一个延续内联执行，其余进入本地队列供负载均衡。
- 依赖注册与完成通知通过按前驱索引分片的互斥锁协议同步；后注册的依赖会直接补偿目标计数，不存在边丢失或重复触发。
- `drain()` 等待全局在途计数归零；`shutdown()` 先 drain 再置停止位、唤醒全部 worker 并 join。信号量获取前的“扫描—等待”顺序保证唤醒不会丢失。
- 提供正确性测试、随机 DAG/动态树/并发唤醒压力测试、200 万任务性能基准和中央锁队列对照基准。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

macOS 最小命令行环境中，如果 `/usr/bin/ar` 是依赖 `xcode-select` 的垫片，CMake 工程会在编译器同目录发现真实 `ar/ranlib` 并自动回退；也可以显式传入：

```bash
cmake -S . -B build \
  -DCMAKE_CXX_COMPILER="$PATH 中可用的 clang++" \
  -DCMAKE_AR=/Library/Developer/CommandLineTools/usr/bin/ar \
  -DCMAKE_RANLIB=/Library/Developer/CommandLineTools/usr/bin/ranlib
```

## API 示例

```cpp
#include "microdag/scheduler.hpp"

int main() {
    microdag::Scheduler scheduler(microdag::SchedulerOptions{8});

    microdag::TaskHandle a = scheduler.submit([] {
        // 数百纳秒级微任务
    });

    microdag::TaskHandle b = scheduler.submit(
        [](microdag::TaskContext& context) {
            context.spawn([] {
                // 运行期动态派生
            });
        },
        {a});

    scheduler.drain();  // 等待所有已提交和运行期派生任务
    scheduler.shutdown();
}
```

也可以使用 `std::span<const microdag::TaskHandle>` 传递动态依赖数组。需要先完整装配静态图再启动 worker 时，可使用：

```cpp
microdag::Scheduler scheduler(microdag::SchedulerOptions{
    .worker_count = 8,
    .start_immediately = false,
});

for (/* graph nodes */) {
    scheduler.submit(task, dependencies);
}
scheduler.start();
scheduler.drain();
```

## 性能基准

默认基准面向验收口径：2,000,000 个任务、8 个 worker、8 条依赖链。每条链内部由前驱计数串行触发，8 条链提供 8 路并发；校验和用于确认每个节点恰好执行且依赖顺序正确。

```bash
./build/microdag_bench --tasks 2000000 --threads 8 --chains 8
```

默认 `--max-ms 80`，总耗时超过 80 ms 时进程返回 `3`。常用参数：

```bash
./build/microdag_bench --tasks 2000000 --threads 8 --chains 8 --work 0
./build/microdag_bench --tasks 2000000 --threads 8 --chains 8 --online
./build/microdag_central_bench --tasks 2000000 --threads 8 --chains 8 --style function
./scripts/compare_perf.sh
```

`scripts/compare_perf.sh` 会构建 Release、运行本调度器与传统中央锁队列 `std::function` 线程池，并输出 `speedup`；默认要求至少 18 倍，可用 `MIN_SPEEDUP=0` 只打印比值。

## Sanitizer 压测

```bash
./scripts/run_sanitizers.sh
```

该脚本分别构建 ASan 与 TSan 版本，运行 CTest 和缩减规模但覆盖随机 DAG、动态任务树、槽位/边复用、多生产者提交与唤醒风暴的压力测试。Apple 平台 ASan 不支持 LeakSanitizer，脚本会设置 `detect_leaks=0`；越界、use-after-free、数据竞争和死锁检查仍然启用。

## 目录

- `include/microdag/scheduler.hpp`：公共 API、内联类型擦除调用对象、`TaskContext`。
- `src/scheduler.cpp`：槽位/边池、无锁队列、工作线程、DAG 触发、drain/shutdown。
- `tests/test_scheduler.cpp`：语义、顺序、动态派生、并发提交、复用和关闭测试。
- `tests/test_stress.cpp`：随机 DAG 与 sanitizer 压力场景。
- `bench/microdag_bench.cpp`：200 万任务验收基准。
- `bench/central_bench.cpp`：中央锁队列索引队列与 `std::function` 两种对照。
- `examples/quickstart.cpp`：最小 API 与动态派生示例。
- `scripts/`：sanitizer 与性能比较脚本。
