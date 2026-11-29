# siptrans — RFC 3261 / RFC 6026 SIP 事务状态机

零外部依赖的 Go SIP 事务层实现，覆盖 RFC 3261 Section 17 的四套事务
状态机与 RFC 6026 的 `Accepted` 态更新。所有定时器由确定性虚拟时钟
驱动，便于在无真实睡眠的情况下测试完整的重传/吸收行为。

## 状态机

| 事务 | RFC 依据 | 状态流 |
| --- | --- | --- |
| `InviteClientTx` | 3261 §17.1.1 + 6026 | Calling → Proceeding → Completed / Accepted(M) → Terminated |
| `NonInviteClientTx` | 3261 §17.1.2 | Trying → Proceeding → Completed(K) → Terminated |
| `InviteServerTx` | 3261 §17.2.1 + 6026 | Proceeding → Completed → Confirmed(I)；Proceeding → Accepted(L) |
| `NonInviteServerTx` | 3261 §17.2.2 | Trying → Proceeding → Completed(J) |

## 定时器（虚拟时钟调度）

- 客户端：A（INVITE 重传，T1 翻倍）、B（Calling 超时 64·T1，6026 后仅
  Calling 态）、C（可选代理超时）、D（Completed 吸收，可靠传输归零）、
  E（non-INVITE 重传，T1 翻倍封顶 T2）、F（64·T1 超时）、K（T4，可靠归零）、
  M（6026 Accepted，64·T1）。
- 服务端：G（终态响应重传，T1 翻倍封顶 T2）、H（等 ACK 64·T1）、
  I（Confirmed 吸收 T4，可靠归零）、J（64·T1，可靠归零）、
  L（6026 Accepted，64·T1）。
- 不可靠传输（UDP）启用 A/E/G；可靠传输（TCP/TLS/…）禁用 A/E/G 且
  D/I/K 归零（立即终止）。

## 事务匹配（RFC 3261 §17.1.3）

匹配键 = 顶部 `Via` 的 `branch`（必须以 `z9hG4bK` 开头，否则拒绝）+
`sent-by`（大小写不敏感）+ `CSeq` 方法。ACK 的 CSeq 方法为 INVITE，
因此仅匹配处于 `Completed` 态的 INVITE 服务端事务（即非 2xx 终态响应
的 ACK）；2xx 的端到端 ACK 携带新 branch，永不匹配事务，直接上交 TU。

## 用法

```go
clock := siptrans.NewClock()
layer := siptrans.NewLayer(clock, transport, tuHandler)
// 客户端事务：创建即发送请求并启动 Timer A/B
invite := siptrans.NewRequest(siptrans.MethodInvite, "host:5060", "UDP", "x", 1)
tx, _ := layer.NewInviteClientTx(invite)
// 入方向消息路由
_ = layer.Receive(msg)
// 服务端事务由 Layer 自动创建并通过 Handler.HandleRequest 上交；
// TU 通过 tx.Respond(resp) 回送响应。
clock.Advance(500 * time.Millisecond) // 驱动虚拟时钟
```

运行测试：`go test ./siptrans/`
