为分布式消息队列 Broker 实现可导入的 Go 分区副本日志与 Leader Epoch 一致性包（零外部依赖），完整实现 KIP-101 风格 Leader Epoch 缓存、ISR 动态扩缩、High Watermark（HW）推进与 Follower 崩溃截断对齐。每个副本维护分段追加日志与单调 (leaderEpoch, startOffset) 映射表；Leader 仅允许将 HW 推进至所有 ISR 副本均已确认的最小 LEO（Log End Offset），且严格保证只有当前 Leader Epoch 内至少有一条记录被全部 ISR 确认后才能推进 HW，防止旧 Epoch 未提交数据被错误暴露。当发生 Leader 切换或 Follower 重启重连时，Follower 须通过 OffsetsForLeaderEpoch 协议与新 Leader 协商精确截断点并截断分叉日志尾，彻底消除仅依赖 HW 截断导致的数据丢失与副本永久分叉问题。同时支持 min.insync.replicas 写保护与 replica.lag.time.max 超时踢出/追平重入 ISR。通过确定性分区/重启故障仿真测试验证多轮切主下已确认消息零丢失、未确认分叉精确收敛与消费者单调读。

## 实现位置

- 可导入包：`partition/`，导入路径为 `prescreen.local/ps-49e98eb022/partition`。
- 核心文件：`partition/log.go`（分段日志与截断）、`partition/epoch.go`（单调 Leader Epoch 缓存）、`partition/replica.go`（副本状态与 Fetch 应用）、`partition/partition.go`（选举、ISR、HW、OffsetsForLeaderEpoch 与重调和）。
- 确定性故障仿真：`partition/consistency_test.go`，覆盖超时踢出/追平、`min.insync.replicas` 写保护、三轮切主、崩溃重启、分叉精确截断、已确认消息零丢失和消费者分页单调读。

验证命令：

```sh
go test ./... -count=1
go test -race ./partition
```
