现代容器镜像无守护进程构建引擎（BuildKit LLB 架构）将全部编译、文件挂载与多阶段拷贝步骤编织成内容寻址的有向无环图（DAG）：每个顶点（Vertex）的精确缓存键不仅包含自身操作指令，还递归依赖上游全部输入端口的内容摘要或慢路径内容哈希（Slow Cache Lookup，如对源码目录按过滤掩码计算校验和）；当多条构建分支在菱形 DAG 中同时命中同一共享公共祖先顶点、且其中一条分支因上下文取消而提前中止等待时，求解器必须保持共享顶点在仍有其余存活等待者时继续执行、仅当全部引用方全部撤回后才真正取消底层工作，并在完成后准确汇总多级 `CacheKey` 溯源链路。请为构建图执行引擎实现可导入的 Go LLB DAG 调度与两级缓存求解包（仅用标准库）。包需实现：带环形依赖检测的拓扑编译与顶点共享去重（同内容顶点仅运行一次）、两阶段缓存解析模型（Fast Digest 快速命中 vs 异步 Slow Content Checksum 匹配与按匹配结果级联跳过下游已就绪子图）、基于独立等待者引用计数隔离的单消费者安全取消语义、以及精确输出每个结果节点完整缓存溯源链。通过菱形共享顶点部分取消不连累存活分支、两级缓存懒求值穿透与拓扑环路阻断测试验证并发安全性。

## `llbsolver` 包

实现位于 `llbsolver/`，仅依赖 Go 标准库，导入路径为
`prescreen.local/ps-d17179d35a/llbsolver`。

- `op.go`：`Op`/`Output` 指令模型与递归内容摘要（`Meta` 折叠全部上游摘要）。
- `compile.go`：`Compile` 三色 DFS 拓扑编译，输出 `CycleError` 环路路径，并按
  递归摘要把同内容子图合并为单个 `Vertex`。
- `cache.go`：并发安全的 `Cache`、`CacheKey`/`CacheRecord` 与 `LevelFast`、
  `LevelSlow` 两级标识。
- `solver.go`：`Solver` 调度器，包含 Fast → 异步 Slow → Exec 的两阶段解析、
  等待者引用计数取消、菱形共享 run 复用与完整溯源链组装。
- `result.go`：`Result` 输出与有序 `Provenance` 链路。

最小用法：

```go
g, err := llbsolver.Compile([]*Output{root.Out()})
if err != nil { /* *llbsolver.CycleError 等 */ }

solver := llbsolver.NewSolver(nil) // 或复用 llbsolver.NewCache()
results, err := solver.Solve(ctx, g)
for _, res := range results {
    for _, key := range res.Provenance { // 输入链在前，自身键在末尾
        _ = key.Level // LevelFast / LevelSlow
    }
}
```

取消语义：每个 `Solve`/解析分支是共享顶点上的独立等待者；取消单个上下文只
撤回自己的引用，最后一个等待者撤回时才取消底层工作并允许后续请求重启顶点。

验证：`go test -race ./...`，覆盖环路阻断、内容去重与拓扑序、慢命中级联跳过、
慢校验和懒异步求值、菱形部分取消、全取消重启、完整溯源链与 32 路并发求解。
