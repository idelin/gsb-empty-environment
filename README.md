为多集群云原生控制面实现可导入的 Go 端点切片（EndpointSlice）聚合与异常摘除引擎包（零外部依赖），接收来自多个成员集群的异步端点变更流并生成拓扑感知的全局路由表。引擎需维护每集群的 resourceVersion 单调水位（丢弃乱序旧版本事件）、按拓扑层级（同可用区 -> 同地域 -> 跨地域）计算加权端点集合，并集成防雪崩熔断摘除策略（Panic Mode）：当某地域或全局健康端点比例低于阈值（如 50%）时，自动回退为包含部分降级节点或按设定上限（maxEjectionPercent）限制最大摘除比例，防止级联过载。同时处理集群失联（Lease 过期）场景：单个集群心跳超时后将其端点标记为 Stale 并在宽限期满后平滑摘除，但若超过半数集群同时失联（疑似控制面网络分区）则冻结摘除保护存量路由。通过确定性模拟测试验证乱序版本号丢弃、拓扑降级、Panic Mode 阈值边界及控制面分区冻结保护。

## 交付实现

- `epsagg/`：可导入引擎包 `prescreen.local/ps-3587eb7d71/epsagg`，仅依赖 Go 标准库。
  - `engine.go` / `types.go` / `config.go`：`Engine`、事件与路由表模型、可调配置。
  - `watermark.go`：每集群 resourceVersion 单调水位，乱序/重复事件丢弃。
  - `lease.go`：心跳 Lease 状态机（Active -> Stale -> Expired）与宽限期。
  - `topology.go`：同 AZ -> 同地域 -> 跨地域层级分类、整数加权与确定性加权抽取。
  - `ejection.go`：Panic Mode 阈值精确整数判定、降级回退、`maxEjectionPercent` 封顶与溢出保留。
  - `clock.go`：可注入 `Clock` 与确定性 `FakeClock`。
- `epsagg/*_test.go`：FakeClock 确定性模拟测试，覆盖水位丢弃、拓扑降级、Panic 阈值边界/封顶/全局作用域、Lease Stale/宽限摘除、严格多数分区冻结与恢复，外加端到端时间线、Example 与并发 race 冒烟。
- `cmd/eps-sim/main.go`：可运行的脚本化多集群模拟演示。
- `epsagg/README.md`：API 语义与用法说明。

## 验证命令

```bash
go test ./...                 # 全部确定性模拟测试 + Example
go test -race -count=3 ./...  # 并发与竞态校验
go vet ./...
go run ./cmd/eps-sim          # 查看脚本化模拟时间线
```
