云原生节点资源运行时（Kubernetes 1.33+ In-Place Pod Vertical Scaling / `PodResize` 架构）支持在不重建容器的前提下动态在线调整运行中 Pod 内各容器的 CPU/内存 `requests` 与 `limits`，但在同一节点上并发受理多个容器扩缩容请求时，Kubelet 必须严格协调期望规格 `Spec.Containers[].Resources`、已准入分配额 `Status.AllocatedResources` 与运行时实际 cgroup 更新结果 `Status.Resize`（`Proposed -> InProgress -> Deferred / Infeasible`），绝不能在节点剩余空闲容量不足或容器已使用内存高于目标新 `memory.limit` 时贸然下调造成 OOM 误杀或节点超卖。请为节点资源管理控制面实现可导入的 Go In-Place Pod Resize 协调状态机包（仅用标准库）。包需实现：严格检查不可变字段修改拦截与 QoS 等级变更拒绝（`Guaranteed/Burstable/BestEffort` 运行期不得改变资源类别）、多容器按 `ResizePolicy`（`NotRequired` 原地热改 vs `RestartContainer` 触发受控容器重启）拆分执行、结合节点实时已分配容量扣除与 `Deferred` 队列优先级重评估（资源释放后自动唤醒延后扩容请求）、以及内存缩容前对 `currentMemoryUsage` 安全余量预检并回退失败动作保持原子视图。通过超卖拦截延迟唤醒、多容器联动重启策略与内存缩容安全回退测试验证可靠性。

## 交付实现

可导入包位于 `resize/`（包名 `resize`，导入路径 `prescreen.local/ps-140c8dec65/resize`），仅使用 Go 标准库。

- 入口：`resize.NewManager(resize.Config{...})`（别名 `NewCoordinator` / `NewResizeManager`，类型别名 `Coordinator` / `ResizeManager`）。
- 核心能力：不可变字段与 QoS 等级冻结、按 `ResizePolicy` 拆分热改/协调重启批次、节点容量投影准入与 `Deferred` 优先级堆队列、资源释放自动唤醒、内存缩容余量预检与逆序补偿回滚、事件日志/订阅与快照 API；全部公开方法并发安全。
- 运行时集成点：实现 `resize.Runtime`（可选实现 `resize.BatchRestarter`）即可对接真实 cgroup/container runtime；`resize.NewFakeRuntime()` 提供带故障注入与用量设置的内存实现。
- 设计与 API 说明见 `resize/README.md`，包文档见 `resize/doc.go`，可运行示例见 `resize/example_test.go`。

验证：

```bash
go build ./...
go vet ./...
gofmt -l resize/
go test ./...
go test -race -count=1 ./...
```

三大可靠性场景测试：`TestOversellInterceptionDefersAndAutoWakes`（超卖拦截与释放后延迟唤醒）、`TestMultiContainerCoordinatedRestartPolicy`（多容器 `NotRequired` 热改 + `RestartContainer` 联动批次重启）、`TestMemoryShrinkSafetyRollback`（内存用量安全余量预检与失败补偿原子回退）。
