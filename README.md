服务网格东西向负载均衡器（Envoy Weighted Least-Request P2C + Slow Start + Panic Threshold 架构）需要在上游节点扩缩容与异构算力权重并存下避免惊群效应打死刚冷启动的实例：当后端健康节点比例低于设定的 Panic 阈值（如 `50%`）时均衡器自动熔断健康检查过滤切入全量节点放行模式以防雪崩；正常模式下新上线或刚恢复健康的实例进入 `SlowStart` 慢启动时间窗，按照 `(elapsed / window)^(1/aggression)` 动态下调其有效参与权重（但不低于 `min_weight_percent` 保底），随后从候选集中无偏抽取两名随机节点（P2C, Power-of-Two Choices）并依据 `active_requests / effective_weight`（含 `weight^bias` 调节指数与同权重随机破平局）挑出最优承压端。请为微服务流量调度面实现可导入的 Go 加权 P2C 慢启动与 Panic 均衡包（仅用标准库）。包需实现：精确时间窗慢启动有效权重连续调升与断链重连窗口重置防惊群状态机、兼容局部性多优先级（Priority Levels / Overprovisioning Factor 溢出按比逐层降级）及 Panic 阈值触发电路、以及支持自定义平滑因子 `ChoiceCount` 与高并发零竞争活跃连接数追踪。通过新扩容冷节点渐进分流曲线校验、跨 Priority 溢出与健康比低于阈值进入 Panic 全放测试验证流量分布准确性。

## 实现：`wlb` 包

`wlb/` 提供了仅依赖标准库的可导入实现：

- `Host`：上游节点，携带静态权重、Priority 层级、原子活跃请求计数与慢启动状态机（`unhealthy → warming → active`）。
- `Balancer.Pick()`：先按各 Priority 的健康度 × Overprovisioning Factor 归一化分配流量占比并随机定层，层内按 Panic 阈值决定是否熔断健康过滤，最后对候选集做 P2C（`ChoiceCount` 可配）最小 `active / effective_weight^bias` 选择，同分随机破平局。
- 慢启动：有效权重按 `(elapsed/window)^(1/aggression)` 连续调升、不低于 `MinWeightPercent` 保底；`MarkUnhealthy → MarkHealthy` 恢复或 `Host.ResetSlowStart()` 断链重连都会重置时间窗。

```go
b := wlb.NewBalancer(wlb.Config{
    PanicThreshold: 50,
    SlowStart:      wlb.SlowStartConfig{Window: 30 * time.Second, Aggression: 1, MinWeightPercent: 10},
})
h := wlb.NewHost("10.0.0.1:8080", 0, 100)
b.AddHost(h)
b.MarkHealthy(h) // 进入慢启动窗口

host, done := b.Pick()
defer done() // 请求结束后释放活跃计数
```

测试：`go test -race ./wlb/`，覆盖冷节点渐进分流曲线、跨 Priority 溢出、Panic 全放与并发释放。
