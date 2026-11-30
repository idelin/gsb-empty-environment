# tailsampling

零外部依赖、可直接导入的 Go 尾部采样基础设施包。面向 OpenTelemetry Collector
一类的高并发观测数据管线，在有限内存内完成以下工作：

- 严格解析、规范化并校验 W3C `traceparent` / `tracestate`；
- 乱序 Span 的调用树缝合、孤儿分支暂挂、后补父节点自动拼接与环路断边；
- 跨主机时钟域偏斜修正，并同时满足父子包含关系与非负网络延迟约束；
- 有状态、确定性的多策略尾部采样、晚到 Span 决策复用与硬内存上限驱逐。

所有 Span 时间均为 Unix 纳秒。原始时间 `StartTime` / `EndTime` 永不被修改，
修正结果写入 `CorrectedStartTime` / `CorrectedEndTime`，因此重复解析和乱序补充
Span 都是幂等的。

## 快速使用

```go
import (
	"time"

	"prescreen.local/ps-6eca29e286"
)

engine, err := tailsampling.NewEngine(tailsampling.Config{
	DecisionWait:        10 * time.Second,
	MaxTraces:           50_000,
	MaxDecisionCache:    50_000,
	AlwaysSampleOnError: true,
	LatencyThreshold:    2 * time.Second,
	LatencyMode:         tailsampling.LatencyTraceSpan,
	StringAttributes: []tailsampling.StringAttributePolicy{
		{Key: "http.status_code", Value: "5", Match: tailsampling.MatchPrefix},
	},
	RateLimit:     &tailsampling.RateLimitConfig{SpansPerSecond: 10_000, Burst: 20_000},
	Probabilistic: &tailsampling.ProbabilisticConfig{Percentage: 1},
})
if err != nil {
	panic(err)
}

result, err := engine.AddSpan(tailsampling.Span{
	TraceID:      "4bf92f3577b34da6a3ce929d0e0e4736",
	SpanID:       "00f067aa0ba902b7",
	ParentSpanID: "",
	Name:         "GET /checkout",
	StartTime:    1_700_000_000_000_000_000,
	EndTime:      1_700_000_000_100_000_000,
	ClockDomain:  "host-a",
})
if err != nil {
	panic(err)
}
if result.Decided {
	// result.Decision.Sampled == true / false
}
```

`AddSpan` 使用注入的时钟；需要确定性重放时使用 `AddSpanAt(span, now)`。
`Tick(now)` 处理 `decision_wait` 到期 Trace，`Flush(now)` / `Close()` 在关闭时
强制决策剩余 Trace。

## 组成

**W3C Trace Context**

- `ParseTraceParent` 只接受严格的小写十六进制 `00` 版本；
- `NormalizeTraceParent` 可先去除首尾空白并转为小写，再做严格校验；
- `trace-id` 必须为 16 字节非全零，`parent-id` 必须为 8 字节非全零；
- `trace-flags` 保留全部 8 位，bit 0 为 sampled；
- `tracestate` 保留成员顺序，最多 32 项，拒绝重复键、非法键值和超长值。

**乱序拓扑与时钟修正**

`Trace.AddSpan` 可接收任意到达顺序的 Span。缺失父节点的分支作为 pending orphan
保留；父节点到达后整棵分支自动拼接。每个 accepted 边在被插入时都会检查
`ParentSpanID` 链；若形成环（包括自环），该条非法边被断开，Span 标记
`CycleDetected` 并写入 `cycle` 诊断，遍历同时设有步数上限，绝不会死循环。

时钟修正以 clock domain 为变量。每个 domain 内所有 Span 使用同一个平移量，
因此节点内相对偏移不变。对父子边使用：

```text
parent.start <= child.start + shift
child.end   + shift <= parent.end
```

对同一 `RPCID` 的唯一 client/server 对，额外使用：

```text
client.start <= server.start + shift
server.end   + shift <= client.end
```

两条约束合成可行平移区间，再选择离父时钟现有偏移最近的解（即最小额外平移）。
若区间为空（例如子 Span 本身长于父 Span），仍会完成修正并输出
`clock_skew_infeasible` / `containment_violation` 诊断，而不是静默丢弃数据。

**采样策略优先级**

`Engine` 的决策顺序固定：

1. `AlwaysSampleOnError`：任一 Span 为 `ERROR` 即保留，并绕过复合配额；
2. `LatencyThreshold`：按修正后的整条 Trace 端到端跨度或根 Span 耗时；
3. `StringAttributeMatch`：任意 Span 的字符串属性匹配（exact / prefix /
   contains / regexp）；
4. `CompositeRateLimit`：高优策略命中后，以 Trace 的 Span 数为令牌消耗量，
   使用每秒令牌桶做复合配额；
5. `Probabilistic`：基于 `TraceID` 的确定性 FNV-1a 映射，作为最终兜底。

第一个错误命中具有绝对优先级。高优策略命中但配额不足时进入概率兜底，最终
`Decision.Reason` 会标记 `rate_limited` 或 `probabilistic`。

**一致性与内存上限**

每个 Trace 首次 Span 到达时启动 `decision_wait`。`AddSpan` / `AddSpanAt` 会在
接入新 Span 前先处理已到期 Trace，因此窗口结束后的晚到 Span 不会进入活跃树，
而是直接复用 `DecisionCache` 中的原决策，并只增加 late-span 计数。

`MaxTraces` 是活跃未决 Trace 的硬上限。达到上限时，按 `firstSeen` 最早者提前
决策并移出活跃集合，然后才接纳新 Trace；`Decision.Early` 标记该提前决策。
`MaxDecisionCache` 是决策缓存硬上限（默认等于 `MaxTraces`），缓存满时淘汰最旧
决策。两个上限均不会超限；被淘汰决策之后的极晚 Span 已超出一致性保留窗口。

## 测试

```bash
go test ./...
go test -race ./...
```

测试覆盖：W3C 边界、乱序多分支孤儿拼接、自环/多节点环断边、跨主机前后倒置的
最小修正、兄弟 Span 相对偏移保持、client/server 非负延迟、错误/延迟/属性/
配额/概率策略、晚到 Span 决策一致、内存满载最旧 Trace 提前决策及缓存上限。
