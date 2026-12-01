# Multi-LoRA 适配器显存槽位管理与请求合批调度

可导入的 Go 包 `prescreen.local/ps-4a36da12ac/lora`，**零第三方依赖**（仅标准库），
为单节点多租户大模型推理服务提供固定 VRAM LoRA 槽位、CPU 宿主缓存槽位与每步合批的
联合调度能力，并用确定性仿真测试验证引用计数安全、防饿死公平性与峰值槽位硬上限。

## 核心语义

- **固定拓扑**：`Config.MaxActiveLoRAs`（显存槽）、`Config.MaxHostLoRAs`（CPU 宿主缓存槽）、
  `Config.MaxLoRAsPerBatch`（单批最多并发 LoRA 种类，且不得超过显存槽数）。
- **请求模型**：`Request` 携带 `AdapterID`、`Rank`（须与注册规格一致）、`SLO` 紧迫度、
  到达 tick 与绝对 `Deadline`；提交时做完整校验。
- **显式状态机**：每个适配器追踪 `Unloaded -> Loading -> Ready -> Evicting -> Unloaded`
  的转换历史与加载延迟（整数 tick，可由 rank/权重/带宽推导或显式覆盖）。
- **联合合批决策**（每个 tick 一次 `Plan`/`OnTick`）：
  - 按 adapter 聚合全部排队请求，评分 = 等待时长 × `WaitPerTick` + SLO 秩 × `SLOWeight`
    + 请求数 × `CountWeight` + 已驻留加成 `ResidentBonus`（命中显存、消除 PCIe 开销）
    + 等待超过 `StarvationThreshold` 后的主导 `StarvationBoost`（防长尾冷 LoRA 饿死）。
  - 平局按最老到达 tick、再按 adapterID 排序；所有 map 决策前排序，结果完全确定。
  - 最高优先级的 Ready 组填入本批（≤ `MaxLoRAsPerBatch`），按请求数 Pin 引用计数；
    随后按优先级为 Unloaded 组 admit 新加载。
- **引用计数安全淘汰**：新 LoRA 换入时优先空槽；否则只选 `Ready && refCount==0`
  （当前批次 + 重叠在途批次的逐请求计数）且本步无排队需求的 LRU 槽淘汰（`Evicting`
  转换完整留痕）。若所有槽位被 Pin 或处于 Loading，则延迟准入并发出
  `load_blocked(all_vram_slots_pinned)`，**绝不强制踢出在途适配器**。
- **两级缓存与延迟**：CPU host 缓存为定长 LRU 且对在途传输加 pin；冷加载耗时
  `fetch + PCIe`，host 命中仅付 PCIe；host 槽全部被 pin 时同样延迟并报
  `host_cache_slots_pinned`。
- **可观测性**：有序 `[]Event` trace（到达/超时/合批/批次完成/加载开始完成/阻塞/
  淘汰/host 淘汰）、逐 tick `Snapshot`、`Stats`（峰值占用、最大批种类、最大等待、
  分适配器加载/淘汰/服务/超时统计）与 `ValidateInvariants`（引用计数 vs 活动批次重算、
  槽位硬上限、状态/映射一致性）。

## 目录结构

- `lora/types.go`：类型、状态机、事件与快照定义。
- `lora/config.go`：`Config`/`PriorityConfig`、默认值、校验与延迟模型。
- `lora/priority.go`：需求聚合与确定性排序（联合策略 + 朴素 resident-first 基线）。
- `lora/pool.go`：VRAM/Host 固定槽位、状态转换、逐请求引用计数、LRU 淘汰。
- `lora/scheduler.go`：`Scheduler`、提交、`OnTick`/`Plan` 联合决策、完成回调、统计与不变量校验。
- `lora/sim.go`：`Run` 确定性 tick 仿真器、`Script`/`Result` 与事件辅助函数。
- `lora/lora_test.go`、`lora/example_test.go`：确定性仿真测试与可运行示例。
- `cmd/lora-demo/main.go`：可运行的场景演示（`go run ./cmd/lora-demo`）。

## 快速使用

```go
import "prescreen.local/ps-4a36da12ac/lora"

cfg := lora.DefaultConfig() // 4 VRAM 槽 / 8 host 槽 / 每批 4 种
sched, err := lora.New(cfg)
if err != nil {
    panic(err)
}
_ = sched.RegisterAdapter(lora.AdapterSpec{
    ID:                 "tenant-a/lora7",
    Rank:               16,
    LoadTicksOverride:  8, // host->VRAM 传输 tick（可选，缺省按权重/带宽推导）
    FetchTicksOverride: 2, // 存储->host 抓取 tick（仅冷加载计）
})
_ = sched.Submit(lora.NewRequest("r1", "tenant-a/lora7", 16,
    lora.SLOCritical, /*arrival*/ 0, /*timeoutTicks*/ 100))

for tick := lora.Tick(0); tick < 1000; tick++ {
    report := sched.OnTick(tick) // 推进加载/批次完成、过期 deadline、执行联合决策
    if report.Plan.Batch != nil {
        for _, group := range report.Plan.Batch.Groups {
            // 将 group.Requests 送往真实推理引擎；tick 模型在 Batch.End 自动完成并解 Pin
            _ = group.Adapter
        }
    }
}
```

仿真与校验直接使用 `lora.Run`：

```go
result, err := lora.Run(cfg, lora.Script{
    Adapters: []lora.AdapterSpec{ /* ... */ },
    Arrivals: []lora.Arrival{ /* {At: tick, Request: ...} */ },
    Horizon:  500,
})
_ = result.Events             // 确定性事件 trace
_ = result.ValidationErrors   // 每 tick 不变量校验（cfg.ValidateEachTick=true）
```

## 确定性仿真验证

```bash
go test ./... -count=1           # 全部测试与 Example
go test -race ./lora/ -count=1   # 竞态检测（引擎本身单线程驱动）
go run ./cmd/lora-demo           # 打印槽位安全与防饿死对比轨迹
```

测试矩阵（均为整数 tick、无随机/墙钟，重复运行与 `-shuffle` 结果一致）：

| 测试 | 验证的性质 |
| --- | --- |
| `TestStateTransitionsAndLoadLatency` | `Unloaded→Loading→Ready` 转换时刻/延迟精确（冷加载 3 tick），请求 admit/complete tick 正确 |
| `TestRefcountSafetyPinnedSlotDelaysAdmission` | 唯一槽被 10-tick 批次 Pin 时冷 LoRA 连续 `all_vram_slots_pinned` 阻塞；淘汰事件决策点 `RefCount=0` 且为 `Ready→Evicting`；H 仅在批次完成后被 LRU 回收 |
| `TestRefcountAggregationAndLRUVictim` | 同一适配器跨两个重叠在途批次逐请求聚合，峰值引用计数=3；B 批次排空后成为 ref0 LRU 受害者（tick 8 淘汰），C 立即入槽 Loading |
| `TestAntiStarvationJointBeatsNaive` | 持续 5 请求/tick 热流 + 两个冷 LoRA：联合策略 C1 在 tick 7 准入（等待 6）、C2 tick 13；朴素 resident-first 直到热流结束才在 tick 61/66 服务；25-tick 紧 deadline 下联合 0 超时，朴素 2 个冷请求超时 |
| `TestDeadlineTimeoutAndLateCompletion` | 排队超时在 deadline tick 转 `TimedOut`；批次越过 deadline 完成标记 `Late` 但不中止计算 |
| `TestSlotHardCapAndFairDrainUnderStress` | 12 冷适配器 + 持续热流、184 请求：逐 tick 快照扫描 VRAM 占用 ≤3、host ≤5、批种类 ≤2；每 tick 不变量校验通过；全部请求完成、0 超时、最大准入等待 6 tick；发生 10 次 LRU 淘汰 |
| `TestHostCacheWarmReloadIsFaster` / `TestHostCacheLRUEviction` / `TestHostCachePinBlocksAdmission` | host 命中重载仅付 PCIe（2→1 tick）；host LRU 淘汰顺序；host 槽被传输 Pin 时延迟准入 |
| `TestDeterministicTrace` | 同一脚本两次运行的事件、快照、请求结果 `reflect.DeepEqual` 完全一致 |
| `TestConfigValidation` / `TestSubmitValidation` | 拓扑约束（批种类 ≤ 显存槽等）与未知适配器/rank 不符/重复 ID 拒绝 |

最近一次本地结果：`go test ./...` 全部通过（12 个测试 + `ExampleRun`），
`go test -race` 通过，`lora` 包语句覆盖率约 88%，`go list -m all` 仅含本模块。

## 设计约束

- 包内不读取墙钟、不使用随机数；时间即整数 tick，保证仿真可复现。
- 决策路径对 map 结果一律排序后使用；测试通过 `TestDeterministicTrace` 锁定等价性。
- 调度器为单线程确定性引擎；嵌入真实服务时由服务步循环串行调用 `OnTick`，
  引用计数与槽位状态无需加锁。
