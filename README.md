OpenTelemetry Collector 的尾部采样处理器（Tail Sampling Processor）需要在内存中缓存整条分布式调用链（Trace）的所有 Span 直到决策等待期（`decision_wait`）结束，再结合全链路特征决定整条 Trace 保留还是丢弃。工程中最容易引发误采样或 OOM 崩溃的机制在于**四态决策优先级与复合策略组合**：一条策略对某条 Trace 的评估结果不是简单的布尔值，而是四态（`Sampled`、`NotSampled`、`InvertSampled`、`InvertNotSampled`）——只要顶层存在任意 `InvertNotSampled`（例如显式过滤掉健康检查路径 `/healthz`！），即使其他策略命中了高延迟 `Sampled`，整条 Trace 也必须被**一票否决丢弃**！而在 `and` 组合策略与 `composite` 按速率配额（`max_total_spans_per_second`）分配子策略的嵌套下，延迟到达的迟到 Span（Late-Arriving Span，在决策做出之后才抵达网关）必须查询固定容量的决策缓存（`decision_cache`），按先前已做出的最终决策立刻放行或丢弃，绝不可为其重新开辟一条孤立的半截 Trace！为可观测性采集网关交付可导入的零外部依赖 Go OpenTelemetry 尾部采样引擎包。规则：1）实现 Trace 缓冲池与严格内存/条数上限保护（`num_traces` 上限触发 LRU 提前淘汰最老未决 Trace 并立即按当前已收 Span 执行决策而非直接丢失！）；2）支持基础策略（`status_code`、`latency` 按整链 `max(end)-min(start)`、`string_attribute` 含 `invert_match`、`probabilistic` 基于 `TraceID` 确定性哈希、`rate_limiting` 令牌桶）以及嵌套复合策略（`and`、`composite` 按 `rate_allocation` 百分比分配全局配额与 `invert` 否决语义）；3）严格遵循四态裁决优先级：`InvertNotSampled > Sampled > InvertSampled > NotSampled`；4）实现 `decision_cache`（区分 `sampled_cache` 与 `non_sampled_cache` 独立容量）处理迟到 Span 的一致性路由，以及定时批量推进决策滴答（Tick）而不依赖真实 `time.Sleep`。验收覆盖 `InvertNotSampled` 一票否决高延迟 `Sampled`、`and`/`composite` 配额分配边界、迟到 Span 查 `decision_cache` 一致放行/丢弃、`num_traces` 满载提前决策淘汰及 `TraceID` 确定性概率采样。

## 交付物：`tailsampling` 包

模块 `prescreen.local/ps-c07fc8b6e7` 下的 `tailsampling/` 是仅依赖 Go 标准库的可导入引擎包（`go list -deps` 验证无第三方依赖）。

### 文件结构

- `tailsampling/model.go`：`TraceID`/`SpanID`/`Span`/`Trace`，整链 `max(end)-min(start)` 延迟计算
- `tailsampling/decision.go`：四态决策、`Invert()` 翻转与优先级组合 `InvertNotSampled > Sampled > InvertSampled > NotSampled`
- `tailsampling/policy.go`：`status_code`、`latency`、`string_attribute`（精确/正则/`invert_match`）、`probabilistic`（FNV-1a 哈希 `TraceID`）、`rate_limiting`（令牌桶）
- `tailsampling/composite.go`：`and`、`invert`、`composite`（按 `rate_allocation` 百分比切分 `max_total_spans_per_second` 独立配额桶）
- `tailsampling/tokenbucket.go`：虚拟时间惰性补充令牌桶，无后台定时器
- `tailsampling/lru.go`：泛型固定容量 LRU，支撑缓冲池与双决策缓存
- `tailsampling/processor.go`：Trace 缓冲池、`num_traces` 满载即时决策淘汰、双决策缓存、`Tick`/`Flush` 批处理
- `tailsampling/clock.go`：`Clock` 接口、`VirtualClock`（手动推进）与 `SystemClock`，全程不使用 `time.Sleep`
- `tailsampling/sink.go`：保留 Trace 与迟到 Span 的输出接口

### 关键语义

- 四态优先级独立于枚举数值，`combine` 按显式优先级取最高裁决；`InvertNotSampled` 一票否决任何 `Sampled`。
- `NumTraces` 满时取最老未决 Trace，基于当前已收 Span 立即评估并写入决策缓存，不静默丢数据。
- 决策缓存拆分为 `sampled_cache` 与 `non_sampled_cache` 两个独立容量 LRU；迟到 Span 命中缓存即按原决策放行/丢弃，不会新建半截 Trace。
- `probabilistic` 对同一 `TraceID` 的 FNV-1a 哈希稳定，重放结果完全确定。
- 所有导出方法带互斥锁；引擎不启动 goroutine，由调用方通过 `Tick` 驱动。

### 快速验证

```bash
go test ./... -count=1 -race -cover
```

测试覆盖：健康检查 `InvertNotSampled` 否决高延迟 `Sampled`、`and`/`composite` 配额边界、迟到 Span 缓存路由、双缓存独立 LRU 容量、`num_traces` 满载提前决策、`TraceID` 确定性概率采样、令牌桶虚拟时间补充以及并发访问。
