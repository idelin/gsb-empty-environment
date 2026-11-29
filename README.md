现代列式分析引擎（如 DuckDB）通过把查询拆分为由 Pipeline Breaker（如 HashJoin Build、HashAggregate、OrderBy）分隔的多个 Pipeline，并在每条 Pipeline 内以固定行数的 Morsel（如 2048 行 DataChunk）为单位向工作线程池动态派发任务，彻底消除静态分区倾斜。复杂查询执行中存在三类极易出错的并发与内存耦合问题：1）DAG 依赖与 Sink-Combine-Finalize 三阶段屏障：子 Pipeline 的全部 Worker 必须完成局部 `Sink` 并经线程安全 `Combine` 归并、再执行唯一一次 `Finalize` 后，才允许唤醒依赖该物理算子（例如 HashJoin Probe 端）的下游 Pipeline，绝不可提前派发或重复 `Finalize`；2）内存预算硬上限与优雅溢写（Out-of-Core Spill）：当所有活跃算子总内存逼近 `MemoryLimitBytes` 时，内存管理器按优先级触发可溢写算子将部分分区刷写到临时块存储（抽象为可注入的虚拟块设备接口），并在 `Finalize` 阶段以受控内存窗口逐分区回读归并，确保任意时刻总常驻内存不超过预算；3）背压取消与错误短路：任意算子遇到错误或 `LIMIT` 满足后须原子取消同查询所有上游/并行 Morsel 并安全释放全部已占内存与临时块，防止 goroutine 泄漏或内存账本归零失败。为向量化查询引擎交付可导入的零外部依赖 Go Morsel-Driven 并行管线与溢写调度包。规则：1）实现 Pipeline DAG 编排器、无锁/低竞争 Morsel 派发与工作窃取调度器，严格执行 `Sink -> Combine -> Finalize -> Unblock Downstream` 屏障；2）实现集中式 `BufferManager` 内存预算会计（支持 `Pin`/`Unpin`/`Evict` 与虚拟块存储溢写）；3）内置两个完整并行物理算子接入该管线验证：支持内存受限分区溢写的并行 `HashAggregate` 与并行 `Build-Probe HashJoin`（含两阶段 DAG 依赖）；4）提供高并发测试（通过 `-race` 检测）覆盖倾斜数据下的并行正确性、严格内存上限触发溢写后的结果一致性、`LIMIT`/错误提前取消无资源泄漏。

## 实现：`morsel` 包

零外部依赖（仅标准库），导入路径 `prescreen.local/ps-da31538006/morsel`。

**核心组件**

- `Executor` / `Pipeline`：Pipeline DAG 编排器。Morsel 通过跨 Worker 共享的原子计数器无锁派发，空闲 Worker 直接从任意就绪 Pipeline 抢 Morsel（工作窃取），消除静态分区倾斜。每条 Pipeline 严格执行 `Sink -> Combine -> Finalize -> Unblock Downstream` 屏障：`Finalize` 由 CAS 保证恰好一次，之后原子递减下游依赖计数并唤醒。
- `BufferManager`：集中式内存预算会计（硬上限，`HighWater` 可证明不越界）。`Reserve` 超预算时按 `SpillPriority` 触发已注册 `Spillable` 的 `Evict`；并发溢写竞争激烈时等待 `Release` 信号重试，仅在真正无可溢写时返回 `ErrOutOfMemory`。
- `BlockStore`：可注入虚拟块设备接口，内置 `MemBlockStore` 与 `FileBlockStore`（落盘 `$TMPDIR` 下目录）。
- `PartitionedStore[V]`：泛型分区溢写哈希表，`Pin`/`Unpin`/`Evict`/`MergeFrom`/`Close`，分区级锁 + `TryLock` 溢写避免 `Reserve -> Evict -> Release` 循环死锁。
- `HashAggregate`：并行 GROUP BY + SUM/COUNT，Worker 私有本地态 + 全局归并，本地与全局分区均可溢写，`Finalize` 逐分区受控回读。
- `HashJoinBuild` / `HashJoinProbe`：两阶段 DAG（Probe Pipeline `DependsOn` Build Pipeline）；Probe 端对每个 Morsel 做 radix 分区后按分区 `Pin` 探测，避免抖动。
- `QueryContext` / `Collector`：错误原子短路（首错即取消全查询）与 `LIMIT` 满足即停；`Executor.Run` 返回前等待全部 Worker 退出并 `Abort` 所有 Sink，保证内存账本与临时块归零。

**示例**

```go
qc := morsel.NewQueryContext()
bm := morsel.NewBufferManager(128 << 10)      // 128 KiB 硬预算
bs := morsel.NewMemBlockStore()               // 或 NewFileBlockStore(dir)
out := morsel.NewCollector(qc, 0)             // 第三个参数为 LIMIT

agg := morsel.NewHashAggregate(bm, bs, out, 64)
ex := morsel.NewExecutor(bm, runtime.NumCPU())
ex.AddPipeline(&morsel.Pipeline{
    Name:     "agg",
    Src:      morsel.NewSliceSource([][]int64{keys, vals}, morsel.DefaultMorselSize),
    NewLocal: agg.NewLocal,
    Global:   agg,
})
err := ex.Run(qc) // 返回后 bm.Used()==0 且 bs.LiveBlocks()==0
```

**测试**

```sh
go test ./morsel/ -race -count=1
```

覆盖：倾斜数据并行正确性、严格内存上限触发溢写后的结果一致性（内存/文件两种块设备）、`Sink->Combine->Finalize->Unblock` 屏障恰好一次与先后顺序、错误与 `LIMIT` 提前取消后的内存/临时块/goroutine 零泄漏。
