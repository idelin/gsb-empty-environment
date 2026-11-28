# xdsbalancer

零外部依赖的 Go gRPC xDS 数据面负载均衡包，覆盖：

- `priority -> weighted_target -> locality -> ring_hash` 分层选点
- 默认 `1.4` 过载因子的精确优先级流量溢出
- `xxHash64` 确定性加权哈希环，顺时针跳过被驱逐或 `TRANSIENT_FAILURE` 端点
- `Success Rate` 均值/标准差算法与 `Failure Percentage` 算法
- `request_volume`、`minimum_hosts` 样本门槛
- `max_ejection_percent` 驱逐熔断护栏
- 连续驱逐线性倍率、`max_ejection_time` 上限与恢复衰减
- `enforcing_percentage` 灰度执行
- `max_requests` / `max_pending_requests` 请求级熔断器

模块路径为 `prescreen.local/ps-269746abfc`，包名为 `xdsbalancer`。

## 快速使用

```go
package main

import (
	"context"
	"fmt"

	xds "prescreen.local/ps-269746abfc"
)

func main() {
	detector := xds.NewOutlierDetector(xds.DefaultOutlierConfig())
	breaker := xds.NewCircuitBreaker(xds.CircuitBreakerConfig{
		MaxRequests:        256,
		MaxPendingRequests: 1024,
	})

	balancer, err := xds.NewHierarchicalBalancer(xds.HierarchicalConfig{
		OverprovisioningFactor: 1.4,
		RingHash: xds.RingHashConfig{
			MinRingSize: 1024,
			MaxRingSize: 8 * 1024 * 1024,
		},
		OutlierDetector: detector,
		CircuitBreaker:  breaker,
		Priorities: []xds.PriorityConfig{
			{
				Name: "P0",
				WeightedTargets: []xds.WeightedTargetConfig{
					{
						Name:   "cluster-a",
						Weight: 9,
						Localities: []xds.LocalityConfig{
							{
								Name:   "zone-a",
								Weight: 2,
								Endpoints: []xds.Endpoint{
									{ID: "a-1", Address: "10.0.0.1:8080", Health: xds.HealthHealthy},
									{ID: "a-2", Address: "10.0.0.2:8080", Health: xds.HealthHealthy},
								},
							},
							{
								Name:   "zone-b",
								Weight: 1,
								Endpoints: []xds.Endpoint{
									{ID: "b-1", Address: "10.0.1.1:8080", Health: xds.HealthHealthy},
								},
							},
						},
					},
					{
						Name:   "cluster-b",
						Weight: 1,
						Localities: []xds.LocalityConfig{
							{
								Name:      "zone-c",
								Endpoints: []xds.Endpoint{{ID: "c-1", Address: "10.0.2.1:8080"}},
							},
						},
					},
				},
			},
			{
				Name: "P1",
				WeightedTargets: []xds.WeightedTargetConfig{
					{
						Name: "fallback",
						Localities: []xds.LocalityConfig{
							{
								Name:      "zone-d",
								Endpoints: []xds.Endpoint{{ID: "d-1", Address: "10.0.3.1:8080"}},
							},
						},
					},
				},
			},
		},
	})
	if err != nil {
		panic(err)
	}

	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	go balancer.RunOutliers(ctx, func(events []xds.EjectionEvent) {
		for _, event := range events {
			fmt.Printf("ejected %s for %s\n", event.HostID, event.Duration)
		}
	})

	result, release, err := balancer.Acquire(ctx, "tenant-42/order/123")
	if err != nil {
		panic(err)
	}
	defer release()
	fmt.Printf("route to %s via %s/%s/%s\n",
		result.Endpoint.Address, result.Priority, result.Target, result.Locality)
	detector.RecordSuccess(result.Endpoint.ID)
}
```

## Priority Failover

`ComputePriorityAllocation` 使用下式计算每个优先级的健康容量：

```text
capacity(Pi) = min(1, healthy(Pi) / total(Pi) * overprovisioningFactor)
```

从 `P0` 开始只消费当前请求所需的流量，因此溢出比例是精确缺口。例如
`P0 = 2/4`、`P1 = 2/4`、因子 `1.4`：

```text
P0 healthy = 0.5 * 1.4 = 0.7
P1 healthy = 1.0 - 0.7  = 0.3
```

所有健康容量耗尽后，剩余缺口才进入降级层；降级流量按优先级从高到低选择有
`DEGRADED` 端点的层级。`Plan()` / `PlanAt(now)` 会实时把被 Outlier Detection
驱逐的端点从健康占比中排除。

## Ring Hash

`RingHash` 在 `[MinRingSize, MaxRingSize]` 内构造环，虚拟节点数按端点权重比例
分配。每个虚拟节点使用 `xxHash64(HashKey + "\x00" + replica)`，按哈希升序排列。

查询从 `xxHash64(requestKey)` 的顺时针第一个节点开始，遇到被驱逐、
`TRANSIENT_FAILURE` 或 `DRAINING` 端点会继续顺时针扫描并回绕。健康过滤发生在
查询阶段，`UpdateHealth` / `SetEjected` 不会重建环；成员重建保留原环大小和未
变化端点的虚拟节点哈希，降低 key 迁移。

使用 `RingHash.Pick` 只接受 `HEALTHY`；需要降级流量时使用
`RingHash.PickServing` 或显式 `PickWithFilter`。

## Outlier Detection

两种算法都要求样本达到 `RequestVolume`：

- **Success Rate**：在满足样本量的主机集合中计算成功率均值和总体标准差，
  成功率严格低于 `mean - StdevFactor*stddev` 才成为候选。该算法还要求满足
  `MinimumHosts` 个有效样本主机。
- **Failure Percentage**：单机失败率严格高于 `Threshold`（百分数）才成为候选。

候选驱逐还会乘以 `detector.EnforcingPercentage * algorithm.EnforcingPercentage / 100`
的灰度概率。算法级 `EnforcingPercentage` 为 `0` 时继承检测器级设置；检测器级为
`0` 时进入 dry-run，不实际驱逐。

`MaxEjectionPercent` 按全部已注册主机数计算，向下取整以严格限制比例；只要
`MaxEjectionPercent > 0` 且至少一个候选，则至少允许驱逐一台。已经处于驱逐期的
主机不会重复计数。

连续驱逐的时长按以下状态机计算：

```text
multiplier = 1 + (consecutiveEjections - 1) * EjectionMultiplier
duration   = min(BaseEjectionTime * multiplier, MaxEjectionTime)
```

驱逐到期后主机进入恢复观察，每次健康评估将连续驱逐计数减一，直到归零。

## Request Circuit Breaker

`CircuitBreaker` 限制并发活跃请求和排队请求：

- `MaxRequests <= 0`：并发不限
- `MaxPendingRequests <= 0`：无排队区，满并发立即拒绝
- 排队按 FIFO 转移槽位；上下文取消会安全释放排队位置
- `Acquire` / `Release`、`AcquireRelease`、`TryAcquire`、`Execute` 均可使用

`HierarchicalBalancer.Acquire` 把选点和熔断器合并为一个请求生命周期，返回的
`release` 必须在 RPC 完成时调用。

## 验证

```bash
go test ./...
go test -race ./...
go vet ./...
```

测试覆盖过载因子精确溢出、加权环确定性/重建、顺时针故障跳过、样本不足不驱逐、
`max_ejection_percent` 护栏、连续驱逐倍率与恢复衰减、灰度执行以及熔断器并发
排队。
