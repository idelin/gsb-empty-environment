ZeRO-3 / FSDP 在计算流与通信流重叠执行参数 `AllGather`、前向/反向计算、激活重计算与梯度 `ReduceScatter` 时，如果模型存在绑定权重（如输入词表 Embedding 与输出 LM Head 共享同一参数张量）或开启微批次梯度累积（`no_sync` 模式仅在最后一个微批次触发 `ReduceScatter`），调度器常错误提前释放仍在被引用的共享全量参数，或因预取并发度失控导致峰值显存突破预算发生 OOM。为训练运行时交付可导入的 Go ZeRO-3 执行计划与精确峰值显存仿真器。输入为计算图拓扑（层序列、每层关联的参数集合——允许多个层引用同一参数 ID、前向/反向算子耗时、激活大小及是否启用激活检查点重计算）、分布式参数（数据并行度 `DP`、微批次数量 `M`、是否 `no_sync`、预取上限 `prefetchLimit` 与显存硬预算 `memBudget`）以及通信带宽模型。规则：为前向与反向生成带计算流/通信流同步事件（`RecordEvent`/`WaitEvent`）的执行时间线，严格维护每个全量参数的引用计数（仅当所有当前已就绪计算任务和共享绑定层的活跃阶段均释放引用后才释放全量参数回退至 `1/DP` 分片！）；反向遇到检查点层时按需先重聚参数完成局部重算再求梯度；在 `no_sync` 模式下前 `M-1` 个微批次把全量梯度累积到本地缓冲区而不发 `ReduceScatter`，仅最后微批次归约散射；在满足 `memBudget` 约束下自动节流预取数量，准确输出总步长、无死锁事件依赖图及按时间点精确统计的峰值显存构成（持久分片+临时全量参数+梯度缓冲+活跃激活）。验收覆盖绑定词表权重跨越首尾层的引用计数防早释、检查点反向重算二次全聚集、`no_sync` 多微批次峰值显存跃升、紧显存预算迫使预取降级不 OOM 以及时间线无环无数据竞争校验。

## 交付：`zero3` 包

可导入包路径：`prescreen.local/ps-1f88ff14cc/zero3`。

```go
res := zero3.Simulate(model, zero3.Config{
    DP: 8, MicroBatches: 4, NoSync: true,
    PrefetchLimit: 2, MemBudget: 260 << 20, Bandwidth: 100 << 30,
})
if err := res.Validate(); err != nil { /* 环 / 非法 WaitEvent / 参数生命周期数据竞争 */ }
fmt.Println(res.TotalTime, res.Peak) // 总步长 + 峰值显存构成（分片/全量/梯度/激活）
```

- `zero3/types.go`：`Model`（层序列 + 可共享的参数 ID）、`Config`（`DP`/`MicroBatches`/`NoSync`/`PrefetchLimit`/`MemBudget`/`Bandwidth`）与带宽模型。
- `zero3/events.go`：双流（compute/comm）时间线 `Op`，完成即 `RecordEvent`，`Waits` 即 `WaitEvent` 依赖边。
- `zero3/sim.go`：调度器。按阶段维护每个全量参数的引用计数（`fwdLeft`/`bwdLeft`），归零才 `Release` 回退 `1/DP` 分片；检查点层反向先重聚参数局部重算再求梯度；`no_sync` 前 `M-1` 个微批次只累积全量梯度，最后微批次 `ReduceScatter`；预取按 `memBudget`（含前向剩余激活 / 反向剩余梯度的保守预留）自动节流降级。
- `zero3/memory.go`：时间戳增量扫描，输出每个事件点的精确显存构成与峰值 `Peak`。
- `zero3/validate.go`：`Result.Validate()` 做 Kahn 无环校验、`WaitEvent` 时序校验、逐参数 `[AllGather完成, Release]` 区间覆盖与重叠检测（无数据竞争）。
- `zero3/sim_test.go`：五项验收测试（绑定权重防早释、检查点二次全聚集、`no_sync` 峰值跃升、紧预算预取降级不 OOM、无环无竞争校验）。

运行测试：`go test ./zero3/ -v`
