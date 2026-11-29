# PagedAttention KV Block Manager & Continuous Batching Scheduler

零外部依赖的 Go 包，覆盖 vLLM 风格 PagedAttention 的核心块管理与 Continuous Batching 调度：

- GPU/CPU 双物理块池，块状态为 `allocated + free + evictable == total`。
- 仅完整块进入 APC 前缀缓存，键为 `hash(parent_hash, block_tokens)`。
- 0 引用完整块进入 LRU 驱逐池；只有空闲块不足时才真正回收最久未用块。
- 对共享未满块追加 Token 时自动 CoW，返回 `CopyGPUToGPU` 指令并递减源块引用。
- `SequenceGroup` 原子调度；Beam 分支的 Swap/Recompute 抢占整组同进同退。
- `SWAP` 使用 CPU Swap 池，组内共享 GPU 块在 CPU 侧去重并带引用计数，恢复时不放大物理占用。
- `RECOMPUTE` 把已生成 Token 拼回 Prompt、释放 GPU 块并放入高优先 Waiting 队列。
- Decode 优先使用 Token 预算，剩余预算按块对齐执行 Chunked Prefill。
- SwapIn 优先于新请求接纳；高水位按最低优先级、同优先级后到先抢占。
- 单序列或原子组超过 GPU 池容量时立即返回容量错误，避免活锁。

## 快速开始

```go
cfg := pagedattention.DefaultConfig()
cfg.BlockSize = 16
cfg.NumGPUBlocks = 256
cfg.NumCPUBlocks = 256
cfg.MaxNumBatchedTokens = 2048
cfg.PreemptionMode = pagedattention.PreemptSwap

sched, err := pagedattention.NewScheduler(cfg)
if err != nil {
    panic(err)
}

group, err := sched.AddRequest(pagedattention.Request{
    ID:           "req-1",
    Prompt:       []pagedattention.TokenID{1, 2, 3, 4, 5},
    NumBeams:     2,
    MaxNewTokens: 32,
    Priority:     10,
})
_ = group
_ = err

for {
    batch, err := sched.Step()
    if err != nil {
        panic(err)
    }
    // batch.Prefill / batch.Decode / batch.CopyOps 为模型执行侧的工作项。
    // batch.Preemptions / batch.SwapIns / batch.Finished 为调度事件。
    stats := sched.Stats()
    if stats.Waiting == 0 && stats.Running == 0 && stats.Swapped == 0 {
        break
    }
}
```

`Step` 在本包内完成确定性的模拟 Token 推进：优先使用 `Request.ForcedTokens`，
否则按序列 ID 与生成位置产生确定的模拟 Token。它适合引擎仿真、容量规划和
调度回归测试；真实推理引擎可使用 `ForcedTokens` 注入模型已选出的 Token。

## 物理块与前缀缓存

```go
mgr, _ := pagedattention.NewBlockManager(cfg)
table := mgr.NewBlockTable()

// 只有累积到 block_size 的完整块才会登记前缀哈希。
copies, err := mgr.AppendTokens(table, []pagedattention.TokenID{1, 2, 3, 4})

// 前缀命中不计入计算 Token，只增加物理块引用。
matched, err := mgr.AttachPrefix(mgr.NewBlockTable(), promptTokens)
hit := mgr.PrefixHit(promptTokens)
```

块生命周期：

1. 新分配块为 `allocated`，`ref_count > 0`。
2. 完整且可缓存的块在最后一个引用释放后转为 `evictable`，留在 LRU。
3. `evictable` 块被前缀命中时重新转为 `allocated`，不搬运 KV。
4. 空闲块不足时从 LRU 头部驱逐 `evictable` 块并转为 `free`。
5. 未满块或非 canonical 重复块在引用归零后直接转为 `free`。

每次导出操作后均可调用 `mgr.CheckInvariant()` / `sched.CheckInvariant()` 校验
引用、LRU、前缀键和池计数。`Stats()` 中的 `GPU.Allocated + GPU.Free +
GPU.Evictable == GPU.Total` 始终成立。

## CoW

```go
base := mgr.NewBlockTable()
mgr.AppendTokens(base, tokens)      // 最后一个块未满
fork, _ := mgr.ForkTable(base)      // 两条序列共享物理块
ops, _ := mgr.AppendTokens(base, []pagedattention.TokenID{next})
// ops 包含 CopyGPUToGPU{Src, Dst, Tokens}
// fork 的 KV 内容保持不变，base 使用新的私有块。
```

CoW 只在 `ref_count > 1` 且需要改写最后一个未满块时触发。最后一个块已满时，
直接在链尾分配新块，不复制旧块。

## 调度与抢占

`SequenceGroup.Priority` 越大优先级越高。调度顺序为：

1. 运行中且 Prefill 已完成的组执行 Decode，先保障其新 Token 块。
2. 若空闲块 + 可驱逐前缀块不足，按最低优先级、同优先级最新到达（LIFO）选择
   整组受害者。
3. Swap 模式将整组放入 CPU 池；Recompute 模式释放 GPU 块并把输出拼回 Prompt。
4. 尝试恢复 Swapped 组。
5. 运行中的 Chunked Prefill 使用剩余 Token 预算。
6. 存在未恢复 Swapped 组，或本步刚完成 SwapIn 时，不再接纳新请求；否则按
   resume 优先、优先级和 FCFS 接纳 Waiting 组。

Chunked Prefill 在 Prompt 尚未结束时向下对齐到 `block_size`，因此
`max_num_batched_tokens` 小于一个完整块时不会接纳新的非完整 Prompt 分片；
完整前缀命中不消耗 Token 预算。

## 容量错误

- `ErrSequenceTooLarge`：Prompt + MaxNewTokens 或当前序列本身超过 GPU 池。
- `ErrGroupTooLarge`：原子 Beam 组超过 GPU 池。Recompute 模式使用保守上界，
  因为分支输出不同且共享前缀可能已被驱逐，重算后不能依赖跨分支共享。
- `ErrSwapCapacity`：CPU Swap 池不足以原子换出整组；调度步会报错而非部分换出。
- `ErrCapacityExceeded` / `OutOfMemoryError`：底层池无法满足分配。

## 测试

```bash
go test ./...
go test -race ./...
```

测试覆盖：

- 前缀哈希链、完整块登记、跨请求零计算命中、LRU 只驱逐 0 引用块。
- CoW 内容隔离与 CopyBlock 指令。
- CPU Swap 往返、Beam 组共享块去重、CPU 容量不足时原子失败。
- 高水位 Beam 组整体 Swap、SwapIn 先于新请求、Recompute 拼回 Prompt 与恢复。
- Decode 优先预算、块对齐 Chunked Prefill。
- 随机并发请求下双模式每步块守恒、最终静默与恢复路径。
