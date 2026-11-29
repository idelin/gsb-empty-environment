为跨云 IPsec VPN 边缘网关实现可导入的 Go IKEv2 协议安全解析与状态机包（仅使用 Go 标准库、零第三方依赖，供网关 IKE 协商引擎直接调用）：
1. 按 RFC 7296 第 3.1 与 3.2 节解析 28 字节 IKE Header（8B Initiator SPI、8B Responder SPI、Next Payload、Version 0x20、Exchange Type、Flags、Message ID、4B Length）及后续通用载荷链，严格校验载荷链总长度与报文头一致、拒绝 Critical 标志置位的未知载荷类型，并拦截载荷后附带的尾部走私字节或空输入。
2. 实现无状态 COOKIE（Notify 类型 16390）防反射放大机制：基于轮换密钥、Initiator SPI、客户端源地址与 Nonce 计算 HMAC-SHA256 令牌；在 IKE_SA_INIT 阶段要求 Responder SPI 为全零，未携带有效 Cookie 时仅回发紧凑 Notify 响应以严格压低放大比，并拒绝过期或跨源复用的 Cookie。
3. 解析 SA 载荷中的 Proposal 与 Transform 子结构并实施安全基线防降级门禁，拦截包含弱加密算法、弱完整性算法、弱 DH 组或截断多提议诱导降级的协商请求，同时按 RFC 7296 第 2.3 节维护 Initiator/Responder Message ID 滑动窗口防重放。
提供完整的 go test -race 单元测试，覆盖合法 IKE_SA_INIT 往返、Cookie 轮换与伪造拦截、Critical 未知载荷拒收、弱 Transform 降级攻击、长度越界/尾部残留字节与并发 Message ID 窗口防重放。
