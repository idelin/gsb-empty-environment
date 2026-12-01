为有状态流计算引擎实现可导入的 Go 算子运行时包（零外部依赖），在多输入通道 DAG 算子之上完整实现 Exactly-Once 语义的 Chandy-Lamport 异步检查点屏障对齐（Aligned Checkpoint Barrier）与多路事件时间 Watermark 推进。每个多输入算子维护各输入通道的独立水印与屏障状态：当某通道收到 checkpointID 屏障后，须在所有其他通道均到达同一屏障前，缓存该通道后续到达的数据记录（同时支持 Unaligned 模式将溢出缓冲记录纳入检查点状态），待全部通道对齐后原子拍摄本地键值状态快照并向下游广播屏障，随后按到达顺序排空被阻塞通道的缓冲记录。事件时间聚合窗口按全局 min(所有非空闲通道 watermark) 触发，支持通道空闲超时标记（Idle Source）避免单路静默卡死全局水印，并处理迟到数据（allowedLateness 期内触发增量修正，超期转侧输出）。通过故障恢复重放测试验证崩溃回滚至任意检查点后最终聚合结果与无故障运行逐条精确一致。

## 实现：`stream` 包

模块路径 `prescreen.local/ps-d9fc8b3430`，仅依赖 Go 标准库（`encoding/gob`、`sync`、`os` 等），导入路径 `prescreen.local/ps-d9fc8b3430/stream`。

- `types.go`：记录/水印/屏障统一元素模型、确定性输出日志、`Clock`/`ManualClock`、哨兵错误。
- `state.go`：带读写锁的键值后端，`Snapshot`/`Restore` 深拷贝保证原子快照；无碰撞的长度前缀复合键编解码。
- `operator.go` / `runtime.go`：多输入算子、每通道水印/屏障/空闲状态、Aligned 与 Unaligned 屏障对齐、全局到达序（`Seq`）排空、同步或 goroutine 异步持久化、恢复重放。
- `window_operator.go`：滚动事件时间窗口、`Aggregator`（内置 Sum/Count）、allowedLateness 内增量修正与超期侧输出、确定性窗口触发/清理顺序。
- `checkpoint.go`：gob 快照模型、`MemoryCheckpointStore` 与 `FileCheckpointStore`（临时文件 + rename 原子提交）。
- `source.go`：带 offset 的可重放 Source（屏障不占 offset）。

### 语义要点

- Aligned：通道在屏障处阻塞，记录/水印进入按 ingress 序的缓冲；全部通道到达后原子快照 KV 状态、广播一次屏障，再按全局 `Seq` 排空缓冲。快照只含屏障前已处理 offset，缓冲元素由 Source 重放。
- Unaligned：屏障到达即向下游广播；屏障后记录仍阻塞缓冲，但溢出缓冲写入检查点（`Pending.Buffers`），恢复时直接重注入，无需 Source 回放。
- 全局水印 = 所有非空闲通道水印的 min；`CheckIdle` 基于处理时间时钟把超时通道标记为 idle 并移出 min，新元素到达时恢复并重新参与计算。
- 窗口在 `watermark >= windowEnd` 触发；fired 窗口保留至 `windowEnd + allowedLateness`，期内迟到记录输出 `Corrected` 增量结果，超期记录走 `EmitLate` 侧输出。

### 验证

- `go test ./...`：单测覆盖水印 min、idle source、两种屏障模式、窗口触发/修正/侧输出、文件存储往返、构造校验。
- `go test -race ./...`：异步检查点与持续写入并发无数据竞争。
- `stream/recovery_test.go`：脚本化多通道负载 + 崩溃注入，分别在 Aligned/Unaligned 下从检查点 1–4 任意点恢复，断言最终物化窗口表、迟到侧输出与 committed offset 与无故障运行一致；最新检查点恢复额外做崩溃后缀逐条严格相等；`stream/recovery_extra_test.go` 覆盖两次崩溃的连续恢复。
