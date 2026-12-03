分布式事务数据库在多个节点独立持有悲观行锁时，单个分片本地无死锁，但跨分片事务 `T1 -> T2 -> T3 -> T1` 会形成隐蔽的全局等待环（Wait-For Graph, WFG），如果异步汇总的边携带过期锁快照产生“幽灵死锁（Phantom Deadlock）”或并发环打破时盲目中止多笔事务，就会大幅损伤正常吞吐。请为分布式事务协调层实现可导入的 Go 全局 WFG 收集、环路检测与牺牲事务裁决包（仅用标准库）。包需实现：1）多副本节点上报带逻辑单调时间戳与锁持有代次的 `WaitFor(waiterTxn, holderTxn, keyDigest, gen)` 边，中心检测器聚合前自动淘汰已提交/已回滚事务残边与过时锁代次抑制幽灵死锁；2）Tarjan 强连通分量与最小闭环枚举算法；3）采用确定性最小代价牺牲策略（优先中止已修改行最少、启动最晚且未持关键瓶颈锁的事务，保证同一死锁环只精确挑出一个 Victim 打破所有重叠环或最小覆盖集避免连锁误杀）。通过并发解锁异步快照竞争、双环交叉共享节点及 Victim 确定性裁决测试验证准确性。

---

## 实现说明（`package wfg`）

根目录即 `package wfg`，仅依赖 Go 标准库，导入路径：

```go
import wfg "prescreen.local/ps-dfd9304b61"
```

### 数据流

- `wfg.NewCollector()`：并发安全的中心聚合器，内部用 `sync.RWMutex` 保护边表、事务元数据与每键最新锁代次。
- `c.Reporter(nodeID)`：每个副本一个 `Reporter`，自带单调逻辑时钟；`r.WaitFor(waiter, holder, key, gen)` 上报一条带 `Seq`（逻辑单调时间戳）与 `Gen`（锁持有代次）的边，返回时间戳。也可直接用 `c.WaitFor(...)` 由中心时钟赋戳。
- 生命周期/锁事件：`c.RegisterTxn(TxnInfo{...})`（记录 `StartSeq`、`ModifiedRows`、`CriticalLock`）、`c.Commit(id)` / `c.Abort(id)`（立即清除关联残边且状态粘性）、`c.Release(holder, key, gen)`（删除该锁代次上的等待边）、`c.Acquire(holder, key, gen)`（推进代次）。
- `wfg.NewDetector(c).Detect()`：先 `Snapshot()`（聚合前压缩淘汰），再 `BuildGraph` → `TarjanSCC`（O(V+E)，排序保证确定性）→ `EnumerateCycles`（规范起点 DFS 枚举全部初等环，每环恰一次）→ `ResolveVictims`（环的最小顶点击中集，分支限界精确求解）。
- 裁决目标层级：先最小化 Victim 数量（重叠环共享节点时只选 1 个共享 Victim；不相交环各 1 个），同基数覆盖再按代价元组 `(ModifiedRows 升序, StartSeq 降序, Critical 优先 false, TxnID 字典序)` 的排序序列做确定性最优；`Victim.Covers` 给出该 Victim 打破的环下标。`wfg.AbortVictims(c, rep.Victims)` 上报中止后可再次 `Detect()` 验证环已全部消除。

### 幽灵死锁抑制

- 终态淘汰：边的任一端事务为 Committed/Aborted 时，摄入即拒绝、终态报告即时删边、快照压缩再扫一遍。
- 代次淘汰：每个 `KeyDigest` 记录观测到的最高锁代次；`edge.Gen < currentGen[key]` 的旧快照边在摄入时丢弃并在快照压缩时清除，计数见 `Report.Drops` / `c.Stats()`。
- 时间戳去重：同一 `(waiter, holder, key)` 边身份在同一副本流内只接受更新的 `Seq`，迟到旧报告计入 `StaleReport`。

### 测试

```bash
go test ./... -count=1          # 功能与确定性
go test -race ./... -count=1    # 并发解锁 vs 异步快照竞争
go test -race -run TestConcurrent -count=10
go vet ./... && gofmt -l .
```

覆盖：逻辑时间戳/代次透传、过期代次与终态残边抑制幽灵死锁、Tarjan SCC 与初等环枚举（含自环、DAG 桥）、单环代价策略五组表驱动用例、双环交叉共享节点只裁决一个共享 Victim（且共享节点代价最高仍被基数优先选中）、共边重叠环、不相交双环各一个 Victim、双向三角形 5 环最小覆盖集大小 2 的确定性选择，以及两个并发压力测试（8 worker × 60 轮上报/解锁 + 4 读者持续 `Detect`；6 worker 终态 churn + 快照读者）。
