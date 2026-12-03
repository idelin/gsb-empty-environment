分布式流批计算调度运行时（Dask / Ray 局部亲和调度架构）需要将海量带多输入数据分片位置提示（Data Locality Preference）、内存占用估算与 DAG 上下游依赖的任务派发给多台拥有本地内存上限的工作节点：既要优先将任务留在已缓存其大部分上游分片的亲和节点避免网络拉取风暴，又必须在热节点本地队列与内存水位触线时触发反向背压与跨节点工作窃取（Work-Stealing）溢出均衡。请为计算调度引擎实现可导入的 Go 亲和感知调度与内存背压控制包（仅用标准库）。包需实现：基于未完成依赖计数与输入字节权重计算任务就绪优先级与每节点期望传输代价、结合软亲和（等待短窗口或立即就近调度）与硬节点能力/内存配额门禁派发、当某工作节点内存驻留逼近高水位时暂停对其派发新父任务而优先推进消费其现有中间结果的下游叶子任务（Depth-First 优先释放内存防集群死锁）、以及空闲节点按负载均衡阈值从过载节点队尾窃取未锁定任务。通过热点分片强倾斜、高内存水位防死锁释放顺序与跨节点工作窃取均衡测试验证吞吐与安全性。

## affinitysched

`affinitysched` 是仅依赖 Go 标准库的亲和感知调度与内存背压控制包，位于
`affinitysched/`，通过逻辑时钟驱动的确定性模拟验证派发决策。

### 核心能力

- **就绪优先级**：`readyScore` 融合任务上游依赖扇入（未完成依赖权重）与输入
  字节权重，重扇入、重输入的任务优先获得调度。
- **期望传输代价**：`ExpectedTransferCost` 按节点汇总非本地缓存分片与非本地
  （或已落盘）上游中间结果的字节数，作为软亲和选址依据。
- **软硬门禁**：能力不匹配、`LockedNode` 锁定、投影驻留内存（运行期
  `EstMemory` 加完成后 `OutputBytes`）超过 `MemoryLimit` 一律硬拒绝；
  `PolicyNearest` 立即就近调度，`PolicyWait` 在 `AffinityWait` 短窗口内等待
  零传输代价的亲和节点，窗口到期自动回退到远端节点。
- **高水位背压**：节点驻留达到 `HighWatermark` 后暂停新父任务，仅放行能立即
  释放本地中间结果的下游消费者；`ReleaseDFS` 按 DAG 深度优先（最深、最接近
  Sink）推进，`ReleaseFIFO` 保持就绪序，从根上避免内存死锁。
- **工作窃取**：空闲节点在受害者队列长度达到 `StealQueueThreshold` 且负载差
  达到 `StealLoadGap` 时，从过载节点队尾窃取未锁定任务，锁定任务永不迁移。
- **活性兜底**：当没有任何任务可放置时，自动驱逐最大驻留中间结果到存储
  （spill-to-disk），保证已校验 DAG 总能推进。

### 快速开始

```go
cfg := affinitysched.DefaultConfig()
scheduler, err := affinitysched.NewScheduler(tasks, nodes, cfg)
if err != nil { /* 处理 DAG/容量校验错误 */ }
stats, err := scheduler.Run()
```

`Config.OnEvent` 可订阅任务启停、远端读取、背压、窃取、spill 与软等待事件。

### 验证

- `go test ./...` 运行全部场景与单元测试。
- `go test -race -count=1 ./...` 运行竞态检测。
- 覆盖热点分片强倾斜、高水位 DFS/FIFO 释放顺序、spill 活性、跨节点窃取均衡、
  软亲和窗口回退、硬门禁与确定性回放等场景。
