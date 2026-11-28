边缘代理与零信任传输网关需要在 TLS 握手边界独立校验原始 TLS 1.3（RFC 8446）记录层与握手层字节流，拦截中间人降级攻击、0-RTT Early Data 重放攻击以及恶意 Record 分片走私。请在当前仓库中实现一个可导入的 Go 包（零外部依赖，仅使用标准库，不提供独立工具程序），提供以下解析与安全状态机能力：

1. **TLS Record 层与 Handshake 分片重组严格解析**：从原始字节流解析 5 字节 TLS Record 头（`ContentType`、`legacy_record_version`、`length <= 16384` 明文上限，拒绝超长或 0 字节握手记录），支持跨多个 Record 重组完整 Handshake 消息，同时严禁在 `ServerHello` 或密钥切换（`ChangeCipherSpec`）边界处残留未消费的明文握手缓冲字节（阻断经典的明文注入/缓冲截断攻击）；严格限制最多 1 条合规的中间盒兼容 `ChangeCipherSpec`（载荷必须精确为单字节 `0x01`），拒绝多条或畸形 CCS 洪水。
2. **ClientHello / ServerHello 扩展解析与降级哨兵（Downgrade Sentinel）强校验**：解析 `ClientHello` 与 `ServerHello` 原始字节（包含 `supported_versions` `0x002b`、`key_share` `0x0033`、`pre_shared_key` `0x0029` 必须作为 `ClientHello` 最后一个扩展、`early_data` `0x002a`、`psk_key_exchange_modes` `0x002d`），拒绝重复扩展类型、长度溢出或尾部未消费字节；严格实现 RFC 8446 第 4.1.3 节降级保护：当客户端支持 TLS 1.3 而收到的 `ServerHello` 协商为 TLS 1.2 或更低版本时，检查 `ServerHello.Random[24:32]` 是否等于 `44 4F 57 4E 47 52 44 01`（TLS 1.2 哨兵）或 `44 4F 57 4E 47 52 44 00`（TLS 1.1 及以下哨兵），命中即判定为中间人降级攻击并立即中止；同时正确识别 `HelloRetryRequest` 固定随机值并校验二次 `ClientHello` 满足 RFC 8446 第 4.1.2 节不可变字段约束。
3. **0-RTT Early Data 防重放与非幂等请求拦截**：维护基于票据标识与 `obfuscated_ticket_age` 窗口的 0-RTT 防重放过滤器（含时钟偏移容忍与过期淘汰），拒绝超出最大 `max_early_data_size` 限制的载荷、同一 PSK 票据的重复 0-RTT 重放，以及按路由策略拦截非幂等操作在 0-RTT 阶段执行。

交付完整 Go 包源码与 `go test` 单元测试，覆盖合法 TLS 1.3 握手与 HRR、TLS 1.2/1.1 降级哨兵拦截、`pre_shared_key` 非末位扩展拒绝、明文缓冲残留注入拦截及 0-RTT 重放/超限阻断等攻防场景。
