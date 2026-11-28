# Gang 调度与 GPU 硬件拓扑分配

零外部依赖的 Go 包，面向多机多卡训练集群控制面。包名 `gang`，模块路径为
`prescreen.local/ps-79a83676aa`。

核心能力：

- `Rack -> Node -> NUMA -> NVLink Island -> GPU` 层级拓扑，GPU 带显存和 RDMA NIC 亲和信息。
- 原子全有或全无 Gang 分配；任何 worker 放不下时不会留下部分占位。
- `STRICT_NVLINK / SAME_NUMA / SAME_RACK / ANY` 硬约束。
- 按通信代价选优：NVLink 岛内、同 NUMA、同节点跨 NUMA、同 Rack 跨节点、跨 Rack，并使用最小交换机跳数打破平局。
- 整机紧凑装箱：优先填满 8 卡节点，避免把一个整机切碎。
- 整作业级优先级抢占；被驱逐作业整组退出，不产生孤儿卡。
- `max_preemption_cost_budget` 沉没成本预算：`GPU 数 × checkpoint_age（小时）`。
- Head-of-line 预留防饿死；只允许不占用预留卡槽的短作业 Backfill。

## 快速使用

```go
func scheduleTraining() error {
topology := &gang.Topology{
	Racks: []gang.Rack{
		{
			ID: "rack-a",
			Nodes: []gang.Node{
				{
					ID: "node-a1",
					NUMAs: []gang.NUMA{
						{
							ID: "node-a1-numa0",
							Islands: []gang.Island{
								{
									ID: "node-a1-nvlink0",
									GPUs: []gang.GPU{
										{ID: "node-a1-gpu0", MemoryMiB: 81920, NICAffinity: []string{"mlx-a1-0"}},
										// ... 其余 GPU
									},
								},
							},
						},
					},
				},
			},
		},
	},
}
if err := topology.Compile(); err != nil {
	return err
}

scheduler, err := gang.NewScheduler(
	topology,
	gang.WithPreemptionBudget(32), // GPU-hours
	gang.WithBackfillLimits(4, 2), // 最多 4 卡、最长 2 小时
)
if err != nil {
	return err
}

job := gang.Job{
	ID:                  "train-16",
	TotalGPUs:           16,
	GPUsPerWorker:       8,
	MinWorkers:          2,
	TopologyRequirement: gang.STRICT_NVLINK,
	Priority:            100,
	CheckpointAge:       0.5, // 自上次 checkpoint 已运行 0.5 小时/卡
}
if err := scheduler.Submit(job); err != nil {
	return err
}
report := scheduler.Schedule()
for _, decision := range report.Decisions {
	// SCHEDULED / PREEMPTED_AND_SCHEDULED / WAITING / BACKFILLED ...
	_ = decision
}
return nil
}
```

`TotalGPUs` 必须能被 `GPUsPerWorker` 整除，`MinWorkers` 不得大于
`TotalGPUs / GPUsPerWorker`。worker 不跨节点；拓扑硬约束按 worker 校验，
`SAME_RACK` 则约束整个 Gang 使用的所有节点。

## 分配语义

`PlanGang` / `PlanGangWithReservations` 是无状态试算接口，占位表为
`map[gpuID]jobID`。分配器按下列顺序最小化：

1. GPU 两两通信代价：同 Island 0，同 NUMA 跨 Island 1，同节点跨 NUMA 4，
   同 Rack 跨节点从 9 开始并叠加交换机跳数，跨 Rack 从 19 开始。
2. 使用节点数。
3. 使用 Rack 数。
4. 分配后仍存在空闲卡的节点数（整机碎片）。
5. 使用节点上的残余空闲卡数。
6. 最大交换机跳数。

`STRICT_NVLINK` 要求每个 worker 的全部 GPU 位于同一个 NVLink Island；
`SAME_NUMA` 要求每个 worker 位于同一个 NUMA；`SAME_RACK` 要求所有 worker
节点位于同一 Rack；`ANY` 无硬约束但仍执行上述打分。

## 抢占与预算

抢占只考虑 `priority` 严格更低的运行中作业。候选组合中的每个作业都按整组
驱逐，随后用剩余占位重新执行完整 Gang 规划，因此不会只释放某个分布式作业的
一部分卡。

每个受害作业的沉没成本为：

```text
allocated_gpus * checkpoint_age
```

候选组合总成本必须 `<= MaxPreemptionCostBudget`。排序依次为成本、受害作业数、
对留存作业拓扑的扰动、驱逐 GPU 数和稳定 ID。预算不足时作业保持 Pending，
决策中返回 `ErrPreemptionBudgetExceeded` 与 `MinimumPreemptionCost`。

被抢占作业状态为 `PREEMPTED`，可用 `Scheduler.Requeue` 重新入队；调度器不会
在驱逐后立即尝试把受害作业塞回，避免抢占抖动。

## 预留防饿死与 Backfill

最高优先级 Pending 作业连续失败时，调度器会：

1. 把低优先级运行作业视为“未来可释放容量”，为高优作业计算最终放置方案。
2. 把该方案中当前已经空闲的 GPU 标记为 reservation。
3. 后续低优作业只能使用 reservation 之外的 GPU。
4. 配置 `WithBackfillLimits(maxGPUs, maxRuntimeHours)` 后，Backfill 还必须满足
   GPU 数和运行时长上限；正数时长上限要求作业声明 `RuntimeHours > 0`。
   `WithoutBackfill` 可完全关闭预留期间的 Backfill。

这样刚释放的卡不会被小作业抢走，同时无关节点上不会拖慢预留作业的短作业仍可
回填。`Reservation(jobID)` 可读取当前预留足迹。

## 主要 API

- `Topology.Compile` / `Validate`：校验并补全层级 ID。
- `PlanGang` / `PlanGangWithReservations`：无状态 Gang 试算。
- `NewScheduler` / `NewSchedulerWithConfig`：构造调度器。
- `Submit` / `Schedule` / `ScheduleWithBudget`：提交与调度。
- `Complete` / `Cancel` / `Requeue`：生命周期管理。
- `RunningJobs` / `PendingJobs` / `Job` / `Occupancy`：状态查询。
- `Reservation`：读取 Head-of-line 预留。

## 验证

```bash
go test -race ./...
go vet ./...
```

测试覆盖：

- 资源不足时 Gang 不产生任何部分占位。
- `STRICT_NVLINK` 与 `SAME_NUMA` worker 级硬约束。
- 8 卡整机优先装箱、跨节点同 Rack 优先。
- 单作业与级联多作业的整组驱逐。
- 沉没成本超预算拒绝，以及预算恰好等于成本时放行。
- 高优预留阻止插队、超大/超时 Backfill 拒绝和安全短作业回填。
