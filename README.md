# BFQ 扇区预算调度器

零外部依赖的 C++17 头文件实现，提供 B-WF2Q+ 虚拟时间、扇区预算、Weight-Raising、同步顺序流 Queue Idling，以及确定性虚拟时钟测试。时间单位为微秒，服务量单位为 512 字节扇区。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

CMake 目标为 `bfq::bfq_scheduler`，公开头文件为 `<bfq/bfq_scheduler.hpp>`。目标通过 INTERFACE 编译选项强制启用 `-Wall -Wextra -Wconversion -Werror`，测试也使用相同告警等级编译。

## 快速使用

```cpp
#include <bfq/bfq_scheduler.hpp>

int main()
{
    bfq::SchedulerConfig config;
    bfq::BfqScheduler scheduler(config);

    bfq::QueueConfig queue_config;
    queue_config.name = "reader";
    queue_config.weight = 100;
    const bfq::QueueId queue = scheduler.add_queue(queue_config);

    bfq::IoRequest request;
    request.sectors = 8;
    request.synchronous = true;
    request.sequential = true;
    scheduler.enqueue(queue, request, 0);

    const bfq::Decision decision = scheduler.next(0);
    if (decision.kind == bfq::DecisionKind::service)
        scheduler.charge(decision.queue, 8, 50);

    const bfq::Decision idle = scheduler.next(50);
    return idle.kind == bfq::DecisionKind::idle ? 0 : 1;
}
```

## 调度语义

- 队列激活时计算 `S = max(V, F_prev)` 与 `F = S + B / w_eff`。选取时先排除 `S > V` 的队列，再选择合格队列中 `F` 最小者；若无合格队列，则将 `V` 推进到最小 `S`。
- 每次 `charge()` 按实际消费扇区推进 `V += actual / sum(w_eff)`，并在预算轮结束时以 `F = S + Σ(actual / w_at_service)` 结算。提前耗尽请求、`budget_timeout()` 或预算耗尽都不会把未消费预算计入虚拟完成时间。
- Weight-Raising 在队列新启动或低频率同步读到达时生效，持续 `weight_raise_duration_us`，期间 `w_eff = w * weight_raise_coefficient`。到期后未消费预算按原权重重新计算完成时间，已消费部分保留当时权重的成本，因此不会追溯惩罚。
- 预算自适应在每轮结束时执行：顺序流增加预算，随机流减小预算，并受 `min_budget`、`max_budget` 约束。
- Queue Idling 仅在刚完成的请求为同步顺序读、队列已空、没有其他 backlog、预测思考时间不超过阈值、且设备未标记为高速无排队惩罚时启用。等待窗为 `idling_slice_us`；同一队列在窗口内的新请求会立即恢复调度，随机流不会进入等待。
- 所有比较使用虚拟完成时间、起始时间和队列 ID 依次打破平局，调度结果不依赖系统时钟或容器遍历的不确定顺序。

## 主要接口

- `add_queue()` / `remove_queue()` / `enqueue()`：管理队列与挂起 I/O。
- `next()`：返回 `service`、`idle` 或 `none` 决策；`service` 时给出队列 ID。
- `charge()`：提交实际服务扇区，返回被接受的数量；完成预算轮或清空请求时自动结算。
- `budget_timeout()` / `expire_budget()`：以实际服务量提前结束当前预算轮，并在仍有 backlog 时重新激活。
- `raise_weight()` / `expire_weight_raises()`：显式控制或推进 WR 窗口。
- `snapshot()`：读取虚拟标签、实际结算值、预算、待服务量、预测思考时间与 WR 状态。
- `stats()`：读取服务、超时、WR 和 idling 计数。
