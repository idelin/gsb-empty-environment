为零信任内网隧道接入节点实现可导入的 Go WireGuard 握手与抗 DoS 校验包（仅使用 Go 标准库、零第三方依赖，可嵌入节点 UDP 接入处理器调用）：
1. 按 WireGuard 协议线格式解析 Type 1（Handshake Initiation，148 字节：4B sender_index 小端、32B unencrypted_ephemeral、48B encrypted_static、28B encrypted_timestamp、16B mac1、16B mac2）与 Type 3（Cookie Reply，64 字节）报文，实现基于标准加密原语的 mac1 恒定时间校验及系统高负载下的 mac2 无状态 Cookie 挑战生成与核验（Cookie 随 2 分钟轮换密钥与对端 IP/端口绑定，校验失败或缺失 mac2 时按策略拒收或仅回发 Cookie Reply）。
2. 实现 Noise_IKpsk2 握手链式状态推进与 TAI64N（12 字节：8B 秒与 4B 纳秒大端序）严格单调递增防重放机制，对每个已认证静态公钥维护最新接受的时间戳，拒绝时间戳小于或等于历史值的重放 Initiation 包。
3. 实现参考 RFC 6479 的 64 位传输计数器防重放滑动窗口（窗口宽度不少于 2048 位）与会话硬生命周期门禁（超过最大消息数或最大存活时长后立即作废密钥），确保高并发包入站场景下无数据竞争。
提供完整的 go test -race 单元测试，覆盖正常握手与 Cookie 挑战、mac1/mac2 篡改、跨 IP 复用 Cookie、TAI64N 相等与倒退重放、滑动窗口乱序与越界重放及并发压测场景。
