反向代理与 API 网关在终止客户端 HTTP/2（RFC 9113）连接时，需要防御 Rapid Reset（`RST_STREAM` 洪水）、`CONTINUATION` 帧无限延续 DoS、HPACK 动态表内存放大炸弹以及 HTTP/2 降级转发至 HTTP/1.1 时触发的伪头/请求走私攻击。请在当前仓库中实现一个可导入的 Go 包（零外部依赖，仅使用标准库），提供原始 HTTP/2 帧与 HPACK 安全解码验证能力：

1. **HTTP/2 连接前言与 9 字节帧头及状态机严格校验**：校验 24 字节客户端前言（`PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n`），逐帧解析 `Length`（不得超过对端通告的 `SETTINGS_MAX_FRAME_SIZE`）、`Type`、`Flags`、`R` 保留位与 31 位 `StreamID`；强制检查流 ID 奇偶性与单调递增、填充长度 `PadLength < PayloadLength`、`SETTINGS` 必须位于 Stream 0 且长度为 6 的倍数、`WINDOW_UPDATE` 增量必须非零且窗口总和不超出 `2^31-1`；严格拦截 `HEADERS`/`PUSH_PROMISE` 未置 `END_HEADERS` 期间插入任何其他帧类型或其他 Stream 的帧，并对连续 `CONTINUATION` 帧数量与总头部块字节数施加硬上限以阻断 `CONTINUATION` 洪水攻击；同时维护滑动时间窗拦截高频 `RST_STREAM`（Rapid Reset）异常流。
2. **独立 HPACK（RFC 7541）解码器与动态表炸弹防护**：自行实现静态表（61 项）、动态表（严格按 `name_len + value_len + 32` 计算表项开销，并校验动态表尺寸更新仅允许出现在头部块最前端且不超过 `SETTINGS_HEADER_TABLE_SIZE`）、变长前缀整数与规范 Huffman 解码（拒绝非全 1 填充位、超过 7 位填充或包含 EOS 符号的畸形 Huffman 串）；对单次头部块解码后的总明文字节数施加膨胀比/绝对上限，精准阻断高压缩比 HPACK 炸弹。
3. **HTTP/2 伪头与 HTTP/1.1 降级走私（H2.CL / H2.TE）阻断**：校验解码后的头部集合严格满足 RFC 9113：所有伪头（`:method`、`:scheme`、`:authority`、`:path`）必须位于普通头之前且不得重复，普通头名必须全小写且不含非法字符，禁止出现连接级头（`connection`、`keep-alive`、`proxy-connection`、`upgrade`、`transfer-encoding`，`te` 仅允许精确值 `trailers`）；拒绝头部名或值中出现 `\r`、`
`、`\x00` 注入；校验 `:authority` 与 `host` 若同时存在必须完全一致，以及 `content-length` 与实际 `DATA` 帧总字节数精确相等。

交付完整 Go 包源码与 `go test` 单元测试，覆盖合法 HTTP/2 请求与 HPACK 编解码、`CONTINUATION` 帧插队与洪水拦截、Huffman 非法填充拒绝、HPACK 炸弹阻断、伪头重复/`\r\n` 注入及 `Content-Length` 与 `DATA` 字节数不匹配走私等攻防场景。
