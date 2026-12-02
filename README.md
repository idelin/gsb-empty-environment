大规模分布式机器学习参数服务器采用有界陈旧同步（Stale Synchronous Parallel, SSP）在严格同步（BSP，易被单个慢节点拖垮）与全异步（ASP，梯度过旧不收敛）之间取得平衡：允许最快 Worker 最多领先最慢 Worker `s` 个时钟步，但动态扩缩容、慢节点故障摘除与参数分片读可见性边界极易引发永久死锁或违反陈旧度上界。请为分布式训练控制面实现可导入的 Go SSP 参数版本与陈旧度协调包（仅用标准库）。包需为每个活跃 Worker 维护本地时钟 `c_w` 与全局最慢时钟 `min_clock`：当 Worker 请求读取参数步 `c` 时，若 `c - min_clock > s` 则阻塞等待直至最慢节点推进或被健康检查摘除；同时保证读可见性语义——读取方必须看到所有时钟 `<= c - s - 1` 的全部更新以及自身此前全部提交的更新，支持按版本向量汇总梯度更新、动态节点加入/退出时的 `min_clock` 重算防死锁唤醒，以及虚拟时钟驱动的掉队节点超时隔离。通过高并发 -race 快慢节点压测、动态摘除最慢节点防死锁与可见性断言测试验证严格 SSP 不变量。

## 实现：`ssp` 包

可导入路径：`prescreen.local/ps-ab02ff8c87/ssp`（仅依赖 Go 标准库，`go 1.22` 语法）。

核心文件：

- `ssp/coordinator.go`：`Coordinator` 维护每 Worker 本地时钟 `c_w` 与 `min_clock`；`Read(ctx, id, c)` 严格执行 `c - min_clock > s` 闸门，阻塞时用广播通道世代唤醒，`Join/JoinAt/Leave/Evict` 每次成员或时钟变更都重算 `min_clock` 并广播，杜绝丢唤醒与自引用死锁。
- `ssp/store.go`：仅追加更新日志 `VersionStore`，按 `cutoff = c - s - 1` 过滤出“全局前缀 + 自身全部提交”的可见集合，按提交序号折叠参数并生成 `VersionVector`。
- `ssp/vector.go`：`VersionVector`（`map[WorkerID]clock`）的合并/提升/相等/确定性字符串。
- `ssp/clock.go`：`Clock` 接口、`RealClock` 与并发安全的 `FakeClock`（虚拟时钟）。
- `ssp/health.go`：`HealthMonitor` 基于时钟跟踪进展时间，`Reap()` 确定性执行超时隔离，`Run(ctx, interval)` 提供真实周期巡检；摘除根慢节点会触发 `min_clock` 重算与唤醒。
- `ssp/worker.go`：`Worker` 句柄（`Read/Commit/Heartbeat/Leave/Evict/Clock`）。
- `ssp/ssp_test.go`、`ssp/example_test.go`：不变量测试与可运行示例。

协议要点：Worker 在 `Read(c)` 入口先宣告本地时钟 `c_w = c` 再评估闸门，因此被阻塞的快节点已计入自身高时钟；当最慢节点推进到 `m` 使 `c - m <= s` 或被摘除、`min_clock` 升高时，等待者必被唤醒。`Commit` 不经闸门、永不阻塞，故 Read/Commit 之间无循环等待。

验证命令：

```bash
go build ./...
go vet ./...
go test -race ./... -count=1          # 全量 + 竞态检测
go test -race ./ssp/ -run TestStress -count=20
```

测试覆盖：高并发 16 Worker × 80 步快慢混合压测（全程断言 `c - min_clock <= s`、快照可见集合/版本向量/数值与独立重算一致，实测最大领先恰为 `s=3`）、`s=0` 严格 BSP 压测（最大领先 0）、`TestDynamicRemovalUnblocksDeadlock`（Evict/Leave 最慢节点后阻塞快节点唤醒且可见集合精确）、`TestVisibility*`（cutoff 边界与 read-your-writes 精确断言）、`TestVirtualClockStragglerIsolation`（FakeClock 超时摘除 + 不误杀等待中的健康节点）、心跳续约、上下文取消重试、成员 churn 与被摘除等待者唤醒报错。
