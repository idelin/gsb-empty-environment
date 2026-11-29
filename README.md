# RFC 9438 CUBIC + RFC 9406 HyStart++

零外部依赖、无系统时钟的 C++17 拥塞控制核心。窗口单位是段（SMSS），
时间由调用方通过 `std::chrono::nanoseconds` 注入，适用于协议栈、仿真器
和确定性回放测试。

## 已实现行为

- RFC 9438 CUBIC：`C = 0.4`、`beta = 0.7`、`K` 计算、`W_cubic(t + RTT)`、
  Reno 兼容 `W_est(t) = cwnd_epoch + alpha_cubic * t / RTT`，以及
  `W_cubic(t) < W_est(t)` 时的 TCP-Friendly 区切换。CUBIC 目标同时限制在
  `[cwnd, 1.5 * cwnd]`。
- Fast Convergence：丢包前 `cwnd < W_max` 时使用
  `W_max = cwnd * (1 + beta) / 2`。
- RFC 9406 HyStart++：每 8 个 RTT 样本形成一轮，比较轮次最小 RTT；
  延迟升高进入 `CONSERVATIVE_SLOW_START`，窗口增长除以 4；RTT 回落则恢复
  普通慢启动；连续 5 轮（进入 CSS 的轮次计入）后设 `ssthresh = cwnd`
  并进入拥塞避免。
- 应用受限/空闲修正：CUBIC 的 `t_epoch` 会扣除 `set_app_limited()` 标记的
  空闲区间，恢复发送后的首个 ACK 不会产生时间跃升造成的窗口突发。
- 单轮恢复保护：`on_congestion()` 的丢包与 ECN 触发共用
  `recover_sequence`；同一恢复轮次中的后续通知不会再次乘性降窗。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

库与测试均以
`-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译。

## 接口

```cpp
#include "rfc_cubic_hystart/cubic_hystart.hpp"

using namespace std::chrono_literals;
using rfc_cubic_hystart::CubicHyStart;

CubicHyStart cc;

// 每个新 ACK 注入虚拟时间、RTT 和确认的段数。
rfc_cubic_hystart::AckEvent ack;
ack.now = 10ms;
ack.rtt = 20ms;
ack.acked_segments = 1.0;
ack.ack_sequence = 100;       // 累计 ACK 序号
ack.app_limited = false;
cc.on_ack(ack);

// recover_sequence 通常是检测到丢包/ECN 时的最高已发送序号。
rfc_cubic_hystart::CongestionEvent congestion;
congestion.now = 10ms;
congestion.trigger = rfc_cubic_hystart::CongestionTrigger::Loss;
congestion.recover_sequence = 120;
cc.on_congestion(congestion);

// 应用无数据可发/恢复发送。
cc.set_app_limited(30ms, true);
cc.set_app_limited(200ms, false);

// 便于栈集成、遥测和测试的只读视图。
auto targets = cc.targets(200ms, 20ms);
auto state = cc.snapshot(200ms);
```

`targets()` 返回原始 `W_cubic(t + RTT)`、`W_est(t)`、当前选择的窗口和
区域（`TcpFriendly`、`Concave` 或 `Convex`）。ACK 增长不会让拥塞窗口低于
当前值；乘法减小只由拥塞事件触发。

## 语义说明

- 本模块以 8 个有效 RTT 样本作为一轮 HyStart++ 采样周期；调用方需对每个
  新 ACK 提供有效的 `rtt`。普通 ACK 的 `rtt` 为零时不会形成 RTT 样本。
- `ack_sequence >= recover_sequence` 表示退出恢复轮次。此前到达的 ACK
  不增长窗口，以避免恢复期误增窗。
- CSS 的 RTT“基线”是触发进入 CSS 的当前轮最小 RTT。后续轮最小 RTT
  严格低于基线时立即回退普通慢启动。
- 初始 `ssthresh` 默认为无穷大；也可通过 `Config` 控制慢启动出口。
