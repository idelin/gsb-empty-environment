边缘安全网关与高防代理需要在进入加密载荷解密前，对原始 UDP 载荷中的 QUIC v1（RFC 9000）与 QUIC v2（RFC 9369）分组执行严格线协议解析、源地址验证与反反射放大（Anti-Amplification）控制，防御攻击者伪造源 IP 利用 QUIC Initial 报文实施流量放大、使用超长非最小变长整数或恶意 Version Negotiation 降级攻击、或伪造 Retry 令牌绕过地址校验。请在当前仓库中实现一个可嵌入的 C++17 静态库（仅提供头文件与库接口，零第三方依赖，自行实现 HMAC-SHA256，`-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译）：

1. **QUIC 变长整数与 Long/Short Header 原始字节流解析**：实现 RFC 9000 第 16 节大端 1/2/4/8 字节变长整数解码器（支持记录原始编码长度以供严格核验）；解析 Long Header（区分 QUIC v1 `0x00000001` 与 QUIC v2 `0x6b3343cf` 不同的包类型位编码：`Initial`/`0-RTT`/`Handshake`/`Retry`，校验 Fixed Bit 为 1、DCID/SCID 长度 <= 20 字节、Initial 报文的 Token 与 Length 边界）；支持解析单个 UDP 数据报中合并（Coalesced）的多个 QUIC 分组，拒绝任何长度越界、DCID 长度非法或客户端首包总 UDP 数据报长度小于 1200 字节（RFC 9000 第 14.1 节防放大最小载荷要求）的非法 Initial 报文。
2. **防反射放大（3 倍字节预算）状态机**：为每个未验证源地址的对端 `(src_ip, src_port, dcid)` 维护接收字节计数与发送字节计数状态机：在源地址通过合法 Retry Token 或 Handshake 确认之前，服务端允许发送的总字节数严格不得超过已接收合法字节数的 3 倍（`tx_bytes <= 3 * rx_bytes`），且防 64 位计数溢出；任何试图触发超额回包的发送请求必须被精确阻断并返回剩余可用预算。
3. **无状态 Retry Token 签发、绑定与防重放核验**：实现基于 HMAC-SHA256 的 Retry Token 编解码器（绑定客户端 IP/端口、原始 DCID `ODCID`、服务端签发时间戳与版本），严格校验客户端二次 Initial 携带的 Token 签名、TTL 过期窗口、源地址一致性与单次使用防重放缓存；同时校验服务端生成的 Version Negotiation 包必须满足随机化未使用位、且客户端侧拒绝响应包含自身当前已支持版本的伪造 Version Negotiation 降级攻击。

交付头文件、源码、构建配置与单元测试，覆盖 QUIC v1/v2 包类型差异、合并多包解析、<1200 字节 Initial 拒绝、严格 3 倍放大预算拦截、Retry Token 跨 IP/过期/重放拒绝以及伪造 Version Negotiation 降级拦截等攻防场景。
