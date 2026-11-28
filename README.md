云原生四/七层统一网关在解析传输层送达的 HTTP/3（RFC 9114）与 QPACK（RFC 9204）原始流字节时，需要拦截攻击者利用重复单向控制流、超额 QPACK 阻塞流（Blocked Streams）耗尽连接内存、保留 HTTP/2 帧类型混淆以及伪头/扩展头走私绕过上层安全路由。请在当前仓库中实现一个可导入的 Go 包（零外部依赖，仅使用标准库），提供以下流解析与安全核验接口：

1. **QUIC 变长整数与 HTTP/3 单向/双向流帧解析**：实现 RFC 9000 变长整数编解码，区分并验证单向流类型（Control `0x00`、Push `0x01`、QPACK Encoder `0x02`、QPACK Decoder `0x03`）：强制校验每条连接最多只能存在一条 Control 流、一条 Encoder 流与一条 Decoder 流（重复打开立即报 `H3_STREAM_CREATION_ERROR`），Control 流首帧必须为 `SETTINGS`（`0x04`）且严禁出现 `DATA`/`HEADERS` 或被关闭；在所有流上严格拒绝已废弃的 HTTP/2 保留帧类型（`0x02`/`0x06`/`0x08`/`0x09`，报 `H3_FRAME_UNEXPECTED`）；在请求双向流上强制校验帧顺序（`HEADERS` → 零或多个 `DATA` → 可选尾随 `HEADERS`，拒绝空帧流或非法顺序）。
2. **QPACK（RFC 9204）静态/动态表与阻塞流上限防御**：实现 QPACK 编码器流指令（Set Dynamic Table Capacity、Insert With Name Reference、Insert With Literal Name、Duplicate）与解码器流指令（Section Acknowledgment、Stream Cancellation、Insert Count Increment），以及请求流 `HEADERS` 块前缀（Required Insert Count 与 Delta Base 解码及防环绕/越界校验）；严格限制动态表容量不超过 `SETTINGS_QPACK_MAX_TABLE_CAPACITY`，且同时等待编码器指令的阻塞请求流数量严格不超过 `SETTINGS_QPACK_BLOCKED_STREAMS`，拦截利用超大 Required Insert Count 制造的无限阻塞与死锁攻击。
3. **HTTP/3 伪头与权限边界核验**：对解码出的请求/响应头校验伪头唯一性、顺序性、全小写字段名、禁止 `\r`/`
`/`\0` 注入与 HTTP/1.1 连接头（`transfer-encoding`/`connection`/`upgrade`），验证 `CONNECT` 与常规请求伪头组合规则、`:authority` 与 `host` 一致性以及 `content-length` 与累积 `DATA` 载荷长度严格一致。

交付 Go 包与单元测试，覆盖合法 HTTP/3+QPACK 动态表乱序到达与解除阻塞、重复控制流拦截、保留 H2 帧拒绝、超额 `QPACK_BLOCKED_STREAMS` 攻击、非法 Required Insert Count 越界及伪头注入走私等测试。
