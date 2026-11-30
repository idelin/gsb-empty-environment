为边缘传输层 QUIC 安全卸载网关实现可导入的 Go QUIC v1 包头安全解析与抗放大防御包（仅使用 Go 标准库、零第三方依赖，供网关数据面直接调用）：
1. 按 RFC 9000 第 16 与 17 节实现 62 位变长整数解码以及长包头（Form=1、Fixed Bit=1、Packet Type、4B Version、0–20 字节 DCID/SCID、Token 与 Length）和短包头（1-RTT）解析，强制校验 Initial 包 UDP 负载不少于 1200 字节、Fixed Bit 必须置位，并拒绝非法连接 ID 长度或截断载荷。
2. 实现 Initial 包地址验证 Token 的认证封装与校验（绑定客户端 IP、原始目标连接 ID 与过期时间，使用 AEAD 或 HMAC-SHA256 防伪造与跨源复用），并按 RFC 9000 第 8.1 节实现未验证对端地址前的严格 3 倍字节放大硬限制：实时追踪累计入站与出站字节数，任何导致出站超过入站 3 倍的发送请求必须立即阻断。
3. 按 RFC 9000 第 6 节与 RFC 9368 实现版本协商（Version Negotiation，Version=0x00000000）解析与防降级校验，核对协商版本集合与传输参数中的 version_information，阻断中间人伪造版本协商包诱导客户端回退至弱草案版本。
提供完整的 go test -race 单元测试，覆盖合法 Initial/Short 包解析、不足 1200 字节 Initial 拦截、3 倍放大硬上限精确触发、伪造与过期 Token 拒收、版本降级攻击拦截及并发连接计数安全。
