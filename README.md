# Kyber-style multi-domain token scheduler

一个可嵌入 NVMe / blk-mq 提交与完成路径的 C++17 多域延迟目标自调优令牌调度库。实现仅依赖标准库与线程库，默认以 `-Wall -Wextra -Wconversion -Werror` 编译。

## 模块

- `kyber::MultiDomainTokenPool`：Read、Write、Writeback/Discard 三个独立令牌域。快速计数使用原子变量，等待队列由每域小锁保护，保证归还与唤醒线性化。
- `kyber::SlidingEpochLatencyEstimator`：固定桶宽环形直方图，按样本数自动轮转统计纪元，聚合最近若干纪元计算 `p50/p90/p99/p999`。
- `kyber::AdaptiveTokenController`：由读域 `p99` 驱动的 `Great/Good/Bad` 三态步进环。读延迟突破目标时立即缩减写域和后台回写域深度；读延迟连续稳定后按步长逐步恢复。任何缩减都不会低于 `ReserveMinTokens`。
- `kyber::KyberTokenScheduler`：把令牌获取、归还和完成延迟采样组合成便于块设备层调用的门面。

## 快速使用

```cpp
#include "kyber_token_scheduler.hpp"

kyber::KyberTokenScheduler::Config config;
config.tokens.read = {32, 64, 2};       // initial, maximum, reserve minimum
config.tokens.write = {32, 64, 4};
config.tokens.writeback = {16, 64, 2};
config.regulation.targets.read = std::chrono::microseconds(200);
config.regulation.targets.write = std::chrono::milliseconds(2);
config.regulation.targets.writeback = std::chrono::milliseconds(5);

kyber::KyberTokenScheduler scheduler(config);

// Submission path.
if (!scheduler.acquire(kyber::Domain::Read)) {
    // Queue full or scheduler is shutting down.
}

// Completion path.  The overload also accepts any std::chrono duration.
scheduler.complete(kyber::Domain::Read, std::chrono::microseconds(45));
```

阻塞式 `acquire()` 在令牌耗尽时进入该域的 FIFO 等待队列。`try_acquire()` 不排队；存在等待者或深度已满时返回 `false`。`acquire_for()` 支持有界等待。`complete()` 返回 `false` 时表示出现了未配对的归还，不会对在途计数做负向更新。

## 关键不变量

- 令牌计数永远不会变成负数。多余的 `release()` 被拒绝并计入 `rejected_releases`。
- 每个域的深度始终位于 `[ReserveMinTokens, maximum]`；将请求深度设为 `0` 也会被抬升到保底值。
- 深度缩减只影响新发放。缩减前已经驻留在驱动队列中的令牌自然排空，在 `in_use` 降到新深度前不会继续超发。
- 唤醒严格按该域的入队顺序进行；超时等待者会从队列中摘除，不影响其余等待者的相对顺序。
- 读域无新样本时不沿用陈旧读延迟触发压制；只要有稳定的非读流量触发评估，写域即可按步长恢复。
- `Bad` 状态按 `current / bad_step_divisor` 缩减，最低到保底值；`Great` 状态每个稳定评估纪元增加 `recovery_step_tokens`，最高到配置上限。

## 独立组件

```cpp
kyber::MultiDomainTokenPool pool(kyber::TokenPoolConfig::uniform(16, 64, 2));
pool.ReserveMinTokens(kyber::Domain::Write, 4);
pool.set_limit(kyber::Domain::Writeback, 1);  // clamped to reserve

kyber::AdaptiveTokenController controller(pool);
controller.record_latency(kyber::Domain::Read,
                          std::chrono::microseconds(900));
controller.evaluate_epoch();
```

`p99()`、`latency_snapshot()` 和 `snapshot()` 可在控制线程中观察（内部通过短临界区取一致快照）。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

测试覆盖：

- 读突发引起的 `p99` 越界会立即缩减两个低优先级域，并保留每个域的保底深度；
- 连续低读延迟纪元后写域和后台回写域逐级恢复；
- 读压力消失后，陈旧读样本不会把后台写永久锁在 `Bad`；
- 8 线程并发获取/归还无负泄漏、无令牌丢失；
- 确定性 FIFO 唤醒顺序与超时摘除；
- 完成路径并发压测。
