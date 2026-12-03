# tcfq — 可嵌入的 C++17 `tc-fq` EDT 调度与 Pacing 整形库

面向虚拟网卡出向调度引擎的纯标准库 C++17 实现，模型对齐 Linux 内核
`sch_fq`（Fair Queue + Earliest Departure Time）。不依赖任何第三方库，
核心引擎使用显式虚拟时钟，行为完全确定，便于在单元测试与仿真中精确验证
微秒/纳秒级整形精度。

## 实现的核心机制

- **五元组散列桶流表**：`FlowKey`（源/目的 IPv4 地址、源/目的端口、协议）
  经字段级 FNV-1a + splitmix64 混合后映射到 2 的幂哈希桶，桶内链式存放
  `Flow` 记录；同一五元组始终复用同一流状态（速率、赤字、队列、统计）。
- **新流 / 老流双队列分离**：新流进入严格优先的 `new_flows` FIFO 并获得
  `initial_quantum` 初始字节预算（对齐 tc-fq 的 IW10  burst 语义）；新流
  在一个预算回合耗尽后自动晋升到 `old_flows`，按 `quantum` 字节赤字轮询
  （DRR）。每个调度时刻先服务新流队列，老流大背压无法饿死新流短包。
- **速率协调推算 EDT**：每流可设置局部 pacing 速率（对应
  `SO_MAX_PACING_RATE` / 套接字 pacing rate），端口可设置全局最大速率
  `port_max_rate_bps`（对应 tc-fq 的 `maxrate`，上游语义即“单流最大发送
  速率”，对应用 `min(flow_rate, port_max)` 协调）。速率派生包的合法发射
  时刻为 `edt = max(now, 流EDT游标)`，随后游标推进
  `ceil(size_bytes * 1e9 / effective_rate)` 纳秒；调用方也可传入显式
  `tstamp_ns`（外部 pacer 的 EDT 提示），仍受 horizon 约束。
- **节流流最小堆回迁**：队首包 EDT 在未来的流从活动队列移出，按队首 EDT
  进入 `std::priority_queue` 最小堆（带 flow id / generation 防陈旧项）；
  `release_due(now)` / `dequeue(now)` 弹出所有 `edt <= now` 的节流流，
  按其新旧层级精准回迁到对应活动 FIFO。
- **horizon 未来窗严格丢弃**：任何接受的 EDT 若满足
  `edt - now > horizon_ns`（默认 10 s，与内核默认一致）即计为
  `DroppedHorizon` 并累加 `horizon_drops`，包不入队、不推进 EDT 链；
  边界 `== now + horizon` 允许通过。显式幻觉时间戳与低速大突发的速率派生
  远未来时间戳都会被拦截。
- **quantum 字节赤字公平发包**：老流（及新流首回合）按回合授予量子，
  `deficit -= 包长`；队首包超过剩余赤字时关闭回合、保留赤字并轮转
  （新流同时晋升老队列），赤字跨回合累积，保证字节级公平且不丢包、不乱序。

## 目录结构

```
include/tcfq/tcfq.hpp        公共 API（值类型、Config、FqScheduler）
src/tcfq_scheduler.cpp       流哈希桶、DRR 双队列、EDT 计算、节流堆实现
tests/test_framework.hpp     零依赖微型测试框架（TEST_CASE/CHECK/...）
tests/sim_helpers.hpp        虚拟时钟驱动与速率测量辅助
tests/test_flow_key.cpp      五元组同一性 / 哈希分布 / 桶扩容
tests/test_horizon.cpp       远未来幻觉包拦截 / 边界 / 非法与限额
tests/test_new_flow_priority.cpp  新流短包低延迟优先（含老流节流场景）
tests/test_drr_quantum.cpp   quantum 精确轮询 / 赤字结转 / 字节公平界
tests/test_pacing_precision.cpp  多流速率精确测量 / 速率协调与端口上限
tests/test_throttle_lifecycle.cpp 堆到点回迁精度 / reset / drain 上限
examples/fq_demo.cpp         端到端确定性仿真与事件轨迹（ctest 冒烟）
CMakeLists.txt               静态库 tcfq + 6 个测试 + demo + ctest
```

## 构建与测试

需要 C++17 编译器（g++/clang++）与 CMake ≥ 3.16；库本身只用标准库。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

也可以直接运行单个测试二进制查看逐项结果：

```bash
./build/test_pacing_precision
./build/tcfq_demo
```

严格校验（本仓库开发时使用）：

```bash
cmake -S . -B build-san -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_FLAGS="-Wall -Wextra -Wpedantic -Wshadow -Werror \
                     -fsanitize=address,undefined -fno-omit-frame-pointer -g" \
  -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined"
cmake --build build-san -j
ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 \
  ctest --test-dir build-san --output-on-failure
```

## 快速使用

```cpp
#include "tcfq/tcfq.hpp"
using namespace tcfq;

Config config;
config.horizon_ns       = 100 * kMillisecondNs; // 100 ms 未来窗
config.quantum_bytes    = 1500;                  // 老流 DRR 量子
config.initial_quantum_bytes = 1500;              // 新流初始预算
config.port_max_rate_bps = 2'000'000;             // 端口全局上限 2 MB/s

FqScheduler sched(config);

const FlowKey video = FlowKey::ipv4(0x0a000001, 5001, 0x0a000009, 443, 6);
sched.set_flow_rate(video, 1'000'000); // 该流局部 1 MB/s

for (int i = 0; i < 32; ++i) {
    sched.enqueue(Packet{/*id=*/0, video, /*size=*/1000, /*tstamp=*/0});
}

// 驱动方拥有虚拟时钟：每个调度节拍推进时间并尽量取空可发包。
for (Nanoseconds now = 0; now <= 50 * kMillisecondNs; now += 10 * kMicrosecondNs) {
    sched.advance_to(now);
    while (auto packet = sched.dequeue(now)) {
        // packet->edt_ns 是合法发射时刻；packet->dequeue_ns 是本次驱动时间。
        // 交给虚拟网卡/驱动发送即可。
        send_to_driver(*packet);
    }
}
```

嵌入方式：链接 CMake 目标 `tcfq`（静态库，PUBLIC 暴露 `include/`），或直接
把 `include/tcfq/tcfq.hpp` 与 `src/tcfq_scheduler.cpp` 加入目标编译。

## 语义约定

- 时间：`Nanoseconds = int64_t`，单调虚拟纳秒时钟，初值 0；`advance_to`
  忽略回退，保证 EDT 不变量。
- 速率：`RateBytesPerSecond = uint64_t`，单位是**字节/秒**（不是 bit/s）；
  辅助函数 `rate_from_bits_per_second` / `rate_from_megabits_per_second`
  做单位换算。速率 0 表示该维度不限速。
- 每包 EDT 在入队时确定并保存在队列项中；同一流内 EDT 单调不减。
- `dequeue(now)` 一次返回一个包（qdisc 语义），内部自动完成到期堆回迁与
  DRR 轮转；`drain(now, max)` 是循环取空的便捷封装。
- 实例非线程安全（与 Linux qdisc 一样由单个发送线程驱动）；多线程嵌入时由
  调用方加锁。

## 需求与验证对照

| 任务要求 | 实现位置 | 验证测试 |
| --- | --- | --- |
| 五元组散列桶 + 新/老双队列分离 | `src/tcfq_scheduler.cpp` `Impl::buckets`、`new_flows`/`old_flows` | `test_flow_key.cpp`；`test_new_flow_priority.cpp` |
| 新流短包低延迟优先、不被老流饿死 | 新层严格优先 + `initial_quantum` + 晋升规则 | `test_new_flow_priority.cpp` 两个用例（含老流全部节流场景，断言到达当拍即返回新包） |
| 远未来 horizon 幻觉包严格拦截 | `enqueue_packet` horizon 判定与计数 | `test_horizon.cpp`（200µs/100µs 窗拒绝、边界接受、低速链截断） |
| 每流速率 × 端口全局速率协调 EDT | `effective_rate = min(...)`、`pacing_duration_ns` | `test_pacing_precision.cpp`（端口 cap 绑定激进流；100k/300k→100k/200k 比例） |
| 最小堆管理节流包并精准回迁 | `ThrottleEntryCompare` 最小堆 + `release_due` | `test_throttle_lifecycle.cpp`（edt−1ns 不放、edt 精确释放、多流按 EDT 排序） |
| quantum 字节赤字公平发包 | DRR deficit / 回合 / 轮转 / 晋升 | `test_drr_quantum.cpp`（quantum=包长严格轮询序列、赤字结转 FIFO、部分排空公平界） |
| 多流 Pacing 速率精确测量与公平 | 虚拟时钟 + 记录 dequeue 时间戳测量 | `test_pacing_precision.cpp`（3 流 @1MB/s 实测误差 <2%，EDT 间隔精确到整数纳秒，dequeue 滞后 ≤ 一个 tick） |

当前测试合计约 1,900 个 CHECK，`ctest` 7/7 全部通过；ASan+UBSan 构建下
全部测试与 10 万包/2000 流压力场景无内存或未定义行为报告。

## 与内核 `sch_fq` 的对应与简化

| 内核 sch_fq 概念 | 本库对应 |
| --- | --- |
| `fq_hash[1024]` 五元组桶（桶内红黑树碰撞排序） | 2 幂哈希桶 + 链式流表 + splitmix 混合 |
| `new_flows` / `old_flows` 双链表 | `std::deque<FlowId>` 双 FIFO + 新→老晋升 |
| `fq_root` 按 `time_to_next_packet` 的红黑树节流流 | `std::priority_queue` 最小堆（EDT 键 + generation） |
| `quantum`（默认 2×MTU=3028）/ `initial_quantum`（默认 10×MTU=15140） | 同名 `Config` 字段，默认值对齐 |
| `maxrate`（单流速率上限，钳制 `SO_MAX_PACING_RATE`） | `port_max_rate_bps` 与 `local_rate_bps` 取 min |
| `horizon`（默认 10s）+ `horizon_drops` | `horizon_ns` + `SchedulerStats::horizon_drops`，严格 drop 策略 |
| `skb->tstamp` EDT / `ktime_get_ns()` | `Packet::tstamp_ns` 提示 + 显式虚拟时钟 |

本库是面向虚拟网卡引擎的确定性重实现：不模拟内核的 timer/watchdog、
`flow_refill_delay`、`flow_plimit`、orphan mask、CE 阈值与 horizon-cap 策略，
这些可在需要时按同一接口扩展。
