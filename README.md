为企业级消息中间件实现可导入的 Go 事务消息与消费重试引擎包（零外部依赖），在持久化日志抽象上提供 Half-Message 写入、Commit/Rollback 终态推进、超时状态回查（Transaction Check）以及消费者阶梯延迟重投与死信队列（DLQ）流转。生产者发送半消息时先落盘至内部不可见主题并生成全局唯一 txID；只有收到 Commit 才原子投递至目标分区，收到 Rollback 则写墓碑丢弃。若超过 checkTimeout 未收到终态指令，状态机按最大回查次数（maxCheckCount）回调注册的事务回查接口，支持返回 Commit、Rollback 或 Unknown（进入下次退避回查），超过最大次数自动回滚并防重复投递（与并发迟到的 Commit/Rollback 严格幂等互斥）。消费侧支持按分区偏移提交与单条 NACK 阶梯重试（可配置延迟阶梯数组），达到重试上限后转入 DLQ 并保留原始主题、分区、偏移与失败原因元数据。通过并发 -race 与虚拟时钟测试验证并发 Commit/回查竞争、幂等去重与 DLQ 守恒。

## txmsg 包

实现位于 `txmsg/`，仅依赖 Go 标准库，模块路径 `prescreen.local/ps-3c262ae496`。

### 分层

- `LogStore`：持久化日志抽象，`Append`/`AppendMulti` 提供单分区与跨分区原子追加，`MemoryStore` 是零依赖参考实现，可替换为磁盘实现。
- `Producer`：半消息事务状态机，内部主题 `__txmsg_half`（不可见）、`__txmsg_state`（终态事件）。
- `Consumer`：分区偏移提交、单条 NACK 阶梯重试、`__txmsg_dlq` 死信与 `__txmsg_offsets` 偏移日志。
- `Clock`：`RealClock` 与可手动推进的 `FakeClock`，用于确定性的超时/退避测试。

### 崩溃安全的提交协议

1. `SendHalf` 落盘半消息并返回 UUIDv4 全局 `txID`。
2. `Commit` 先持久化 commit 事件，再通过一次 `AppendMulti` 原子写入目标消息与 delivered 标记；重启时只重放无 delivered 标记的 commit，保证恰好一次。
3. `Rollback` 写墓碑；重复或迟到的 Commit/Rollback 与回查决策在同一互斥状态机内幂等互斥。
4. 回查返回 `Commit`/`Rollback`/`Unknown`，`Unknown` 按指数退避进入下一次，超过 `MaxCheckCount` 自动回滚。

### 消费语义

- `Ack` 在前置偏移全部结算后才推进分区水位，水位持久化到日志。
- `Nack` 按 `DelayLadder` 延迟重投，超过 `MaxAttempts` 转入 DLQ，记录原始主题、分区、偏移、尝试次数与失败原因。
- 重启后从偏移日志恢复水位，未结算记录自动重放，DLQ 不重复。

### 测试

```bash
go test -race -count=2 ./...
go test -cover ./...
```

测试覆盖并发 Commit/Rollback/回查竞争、幂等去重、阶梯延迟、DLQ 守恒、生产者与消费者崩溃恢复，均通过 `-race` 与虚拟时钟驱动。
