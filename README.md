微服务治理中间件（Sentinel 架构）依靠固定窗口切片组成的环形时间窗（LeapArray）实时统计每条资源路径最近 1–60 秒内的 QPS、并发数、慢调用比例（Slow Request Ratio）与异常比例，进而驱动三态熔断器（`Closed -> Open -> Half-Open`）保护核心服务免受雪崩冲击；一旦跨窗格时间跳过多个周期未清理旧桶数据，或者并发多个 goroutine 在时间窗格翻页瞬间竞争重置同一个桶却未用 CAS 绑定窗格起始时间戳，就会将历史陈旧错误率计入新周期引发误熔断。请为流量防卫网关实现可导入的 Go LeapArray 滑动窗与多策略熔断器包（仅用标准库）。包需实现：严格基于 `windowStart` 对齐的环形原子桶数组（遇到过期旧桶时通过原子 CAS/互斥重置槽位并归零计数器，绝不把上个周期残留值带入当前窗）、准确支持同时刻多线程并发读写（`-race` 无数据竞争）、三套熔断策略（慢调用比例 + 最小请求数 `minRequestAmount` 门禁、异常比例、连续异常数）及精确的熔断休眠期（`retryTimeoutMs`）后半开单次/受控探测恢复与失败重开。通过跨多周期静默跳变、并发 `-race` 窗格翻页竞争与半开探测并发隔离测试验证准确性。

## 实现

模块 `prescreen.local/ps-465d7679b9`，仅依赖标准库，含两个可导入包：

- `leaparray`：固定切片环形滑动窗（LeapArray）。
  - `WindowWrap` 以原子 `windowStart` 绑定窗格起始毫秒时间戳，`MetricBucket`
       全部计数器均为 `sync/atomic` 原子变量。
  - 槽位首装用 `atomic.Pointer.CompareAndSwap` 收敛竞争；旧桶复用先进入
       每槽互斥区、二次校验 `windowStart`，先归零计数器再发布新窗口起始时间，
       上个周期的残留值不可能进入当前窗。
  - 跨多个周期静默跳变时，过期窗格在 `SnapshotNow`/`Values` 中被剔除，
       并在下次触达时原子重置。
  - 并发计数 `IncreaseInFlight/DecreaseInFlight` 独立于桶生命周期，
    翻页不会丢失在途请求。
  - `Clock` 接口与 `FakeClock` 支持确定性时间推进测试。
- `circuitbreaker`：三态（`Closed/Open/HalfOpen`）多策略熔断器。
  - 策略：`StrategySlowRequestRatio`（带 `MinRequestAmount` 门禁）、
    `StrategyErrorRatio`（同样带门禁）、`StrategyErrorCount`（连续异常数）。
  - `RetryTimeoutMs` 精确控制休眠期；到期后进入 HalfOpen，按
    `HalfOpenMaxProbes`（默认 1）发放受控探测令牌，其余请求隔离拒绝。
  - 探测全部成功才回到 Closed 并清空统计；任一探测失败立即重开 Open
    并重启休眠计时；`HalfOpenTimeoutMs` 可回收卡死的探测轮次。

### 用法示例

```go
import (
    "errors"

    "prescreen.local/ps-465d7679b9/circuitbreaker"
)

b, _ := circuitbreaker.New(circuitbreaker.Rule{
    Strategy:         circuitbreaker.StrategyErrorRatio,
    Threshold:        0.5,
    RetryTimeoutMs:   5000,
    MinRequestAmount: 10,
    StatIntervalMs:   10000,
    SampleCount:      10,
})

tok, err := b.Allow()
if err != nil {
    return // ErrOpen：快速失败
}
if err = callDownstream(); err != nil {
    tok.Error(rtMs) // 或 tok.Complete(err) 自动计时
} else {
    tok.Success(rtMs)
}
```

### 测试

- `go test -race -count=1 ./...`
- 覆盖：窗格对齐与翻页归零、跨 10 个周期静默跳变、过期窗剔除、
  16 goroutine 并发翻页 `-race`、首装 CAS 收敛、三策略触发与门禁边界、
  休眠期毫秒级精确性、半开单/多探测隔离、失败重开与陈旧数据防误熔断。
