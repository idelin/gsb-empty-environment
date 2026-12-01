为边缘网关实现可导入的 Go HTTP/2 连接与流状态机包（零外部依赖），在字节帧层完整实现 RFC 9113 流生命周期、连接级与流级双向流量控制窗口、SETTINGS 动态生效与 RFC 9218 可扩展优先级调度器。严格校验流 ID 奇偶性与单调递增、帧长度上限（MAX_FRAME_SIZE）、CONTINUATION 连续性（禁止在 HEADERS 与 END_HEADERS 之间插入任何其他帧或切流）、半关闭与关闭态非法帧（区分 Stream Error RST_STREAM 与 Connection Error GOAWAY）。流量控制必须处理 INITIAL_WINDOW_SIZE 变更导致所有活跃流发送窗口变为负值的场景，窗口溢出 2^31-1 时必须触发 FLOW_CONTROL_ERROR，且发送调度器须按 RFC 9218 urgency(0..7) 与 incremental 标志在剩余连接窗口与流窗口内公平切分 DATA 帧。通过单元测试覆盖负窗口恢复、CONTINUATION 违规阻断、GOAWAY 优雅排空（保留 <= last_stream_id 的在途流并拒绝新流）以及优先级抢占与轮询公平性。

## 实现：`h2state` 包

纯标准库实现的 HTTP/2 字节帧状态机，导入路径 `prescreen.local/ps-234535a0f1/h2state`，无 goroutine、无外部依赖，由调用方负责读写与序列化。

- `frame.go`：9 字节帧头编解码（`ReadFrame`/`RawFrame.Marshal`）、全部 RFC 9113 帧类型与 RFC 9218 `PRIORITY_UPDATE`、构造器与载荷解析。
- `stream.go`：七种流状态（idle/reserved/open/half-closed/closed）与 RFC 9113 §5.1 帧合法性矩阵 `canReceive`。
- `flow.go`：有符号流量控制窗口，支持 INITIAL_WINDOW_SIZE 负窗口、`2^31-1` 溢出 FLOW_CONTROL_ERROR、接收侧 WINDOW_UPDATE 记账。
- `settings.go`：默认值、逐参数取值边界校验（窗口/帧长/ENABLE_PUSH）与动态生效。
- `scheduler.go`：RFC 9218 调度器，urgency 0..7 抢占、同级非增量 FIFO 优先于增量轮询，`Choose` 感知流/连接窗口阻塞。
- `conn.go`/`conn_send.go`：连接状态机 `Conn`，CONTINUATION 连续性拦截、奇偶与单调校验、GOAWAY 排空、Stream/Connection Error 分流（RST_STREAM vs GOAWAY）、`SendAvailable` 窗口感知 DATA 切帧。
- `errors.go`：错误码与 `StreamError`/`ConnectionError`/`StateError` 类型化错误。

运行测试：`go test ./...`（`-race` 已验证，覆盖率约 84%）。
