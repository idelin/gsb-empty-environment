# CAKE Gateway

面向边缘网关与虚拟路由器的零外部依赖 C++17 流量整形核心。实现组合了
8 路组相联流分类、DRR++ 稀疏/大象双队列调度、单流 COBALT AQM、BLUE
概率惩罚，以及全局缓冲区溢出时的 Fattest-Flow 头部驱逐。

公开实现全部位于 `include/cake_gateway.hpp`，可直接嵌入；`cake_gateway`
静态库目标用于常规 CMake 集成。代码以
`-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警构建。

## 文件布局

```text
include/cake_gateway.hpp    完整公开 API 与内联实现
src/cake_gateway.cpp       静态库锚点
tests/test_cake_gateway.cpp 无第三方依赖的单元测试
CMakeLists.txt             库、测试和安装规则
```

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

也可以直接使用头文件：

```cpp
#include "cake_gateway.hpp"
```

安装后通过 CMake 使用：

```cmake
find_package(cake_gateway 1 CONFIG REQUIRED)
target_link_libraries(your_target PRIVATE cake::gateway)
```

所有时间量均为单调递增的纳秒整数 `cake::Timestamp`。测试中直接传入合成
时间即可，不需要系统时钟。

## 快速使用

```cpp
#include "cake_gateway.hpp"

#include <array>
#include <cstdint>

cake::GatewayConfig config;
config.set_count = 4096;             // S 个组，每组固定 8 槽
config.max_total_bytes = 8U << 20U;  // 全局字节上限
config.max_total_packets = 16384;    // 全局报文上限
config.drr.quantum = 3000;           // 稀疏流初始量子（字节）
config.cobalt.target_ns = 5'000'000;
config.cobalt.interval_ns = 100'000'000;
config.blue.freeze_time_ns = 1'000'000'000;

cake::CakeGateway gateway(config);

const std::array<std::uint8_t, 4> client{192, 0, 2, 10};
const std::array<std::uint8_t, 4> server{198, 51, 100, 20};
const cake::FlowKey key = cake::FlowKey::ipv4(
    client, server, 49152, 443, cake::kUdpProtocol);

std::int64_t now_ns = 0;
const auto admitted = gateway.enqueue(
    key, cake::Packet{42, 1200, cake::EcnCodepoint::Ect0}, now_ns);

if (admitted.status == cake::EnqueueStatus::Enqueued) {
    const auto output = gateway.dequeue(now_ns + 250'000);
    if (output.status == cake::DequeueStatus::CongestionMarked) {
        // output.packet->ecn == EcnCodepoint::Ce
    }
}

gateway.tick(now_ns + 2'000'000'000);  // 驱动空闲 BLUE 概率衰减
```

`CakeGateway` 不是线程安全的；每个整形实例应由一个队列执行上下文独占，
或由调用方在实例外串行化。

## 行为约定

### 8 路组相联分类表

- 五元组经 FNV-1a 与 SplitMix64 混合后映射到 `S` 个组之一，每组严格 8 槽。
- 同五元组命中时复用已有流并刷新槽的最近使用序号。
- 未命中时优先使用空槽；组满时优先替换最近最少使用的空闲流槽；若没有
  空闲流，则替换组内 LRU 槽。
- 替换仍在排队的流会同步清理其调度链表、释放其报文并计入分类驱逐统计。
- `max_total_bytes` 与 `max_total_packets` 是所有活动流共享的硬上限。

### DRR++ 双链表

- 流第一次从空队列变为非空时获得 `quantum`，挂入 `NewFlows` 尾部。
- 调度器始终先查看 `NewFlows`，再查看 `OldFlows`，因此稀疏交互流不会排在
  已有大象流之后。
- 每次出队扣除完整报文长度；队列未空且量子降到 `<= 0` 时，加回一个
  `quantum` 并降级到 `OldFlows` 尾部。`OldFlows` 内量子耗尽后轮转到尾部。
- 队列彻底排空的流退出活跃链表。`OldFlows` 流排空后再收到报文时，会以全新
  `NewFlows` 身份重新激活并获得新量子。

### COBALT 与 ECN

每个流持有独立 `CobaltBlue` 状态机。出队时以报文入队时间计算
`sojourn = now - enqueue_ns`：

- 排队时延连续达到 `target` 满 `interval` 后进入 dropping 状态并立即执行
  首次动作；此后按 `interval / sqrt(count)` 计算 `drop_next`。
- ECN 可用报文（ECT(0)、ECT(1)）置为 `CE` 并继续交付；非 ECN 报文被丢弃。
- 时延回落到 `target` 以下时退出 dropping，`count` 立即折半，并在后续每个
  `interval` 继续指数折半，最低为 1。
- `DequeueStatus::CongestionMarked` 的返回报文已经携带 `EcnCodepoint::Ce`；
  `DequeueStatus::Dropped` 时 `packet` 为空，`drop_reason` 为
  `DropReason::Cobalt`。

### BLUE 惩罚与 Fattest-Flow Head Drop

- 全局缓冲区不足时，每次驱逐当前字节数最大的流（并列时选择报文数更多、
  流序号更早者）的队首报文，直到新报文能容纳；新到达的稀疏报文不会仅因
  尾部空间不足而被无条件丢弃。
- 每次上述溢出驱逐都会把受害流的 `p_drop` 增加 `blue.increment`，并封顶于
  `blue.max_probability`。
- 非 ECN 的 UDP 流在 `p_drop > 0` 时按该概率在入队前被强制丢弃；ECN 可用
  流不受 BLUE 强制丢弃影响，由 COBALT 打 CE。
- 流队列持续空闲达到 `freeze_time` 后，每经过一个完整空闲周期，
  `p_drop` 减少 `blue.decrement`，最低为 0。除常规操作外可调用 `tick()`
  在纯空闲期间主动推进该衰减。

## 结果与统计

`EnqueueResult` 提供入队状态、是否发生分类槽替换、溢出驱逐报文/字节数。
`DequeueResult` 提供交付状态、可选报文、所属流和丢弃原因。

`GatewayStats` 汇总全局计数。`flow_stats(key)` 返回指定流的队列长度、字节数、
当前 DRR 链表、量子、队首报文 ID、COBALT 状态、BLUE 概率及逐流计数。
`oldest_packet_id` 可用于直接确认 Fattest-Flow 驱逐的是队首而非队尾包。

## 测试覆盖

测试程序包含以下场景：

- 单组 8 个不同五元组全部共存，同流复用，第九流触发可预测替换。
- 组满时优先驱逐空闲槽，即使该槽比其它活动槽更近被访问。
- DRR++ 初始量子、量子耗尽降级、OldFlows 排空和重新以 NewFlows 激活。
- 大象流进入 OldFlows 后，新稀疏流仍被优先调度。
- COBALT 对 ECT 报文打 CE、对非 ECN 报文丢弃、`count` 指数衰减。
- BLUE 溢出递增概率、非响应 UDP 强制丢包、空闲超时概率衰减。
- 全局溢出只从 Fattest Flow 队首驱逐，保留较小交互流与新到报文。
- 全局报文数上限同样触发 Fattest Flow 队首驱逐。
