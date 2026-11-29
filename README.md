为金融消息总线 AMQP 安全接入代理实现可导入的 Go AMQP 0-9-1 原始帧解析与通道防走私状态机包（仅使用 Go 标准库、零第三方依赖，可嵌入代理 TCP 字节流处理层调用）：
1. 严格解析 AMQP 0-9-1 协议握手头（AMQP\x00\x00\x09\x01）、7 字节帧头（1B Type：Method=1/Header=2/Body=3/Heartbeat=8、2B 大端 Channel、4B 大端 Size）及帧尾终止符 0xCE，拦截非法帧尾字节、超过协商 frame-max 上限的帧、Channel 0 上的业务消息帧以及非 0 Channel 上的 Heartbeat 帧。
2. 维护按 Channel 独立隔离的 Method→Content-Header→Content-Body 严格帧序列状态机，精确核对 Content-Header 中 64 位 body-size 与后续所有 Body 帧累计字节数：若 Body 帧累计长度超过声明值，或在尚未收齐声明字节前同一 Channel 插入新的 Method/Header 帧，立即判定为帧走私并阻断连接。
3. 实现 Channel 生命周期与权限隔离门禁：拒绝在未完成 Channel.Open 握手、已关闭或超出协商 channel-max 上限的通道号上收发任何帧，防止恶意客户端利用未授权通道号越权投递或窃取跨业务队列消息。
提供完整的 go test -race 单元测试，覆盖合法多帧消息重组与多 Channel 并发复用、非 0xCE 帧尾与超 frame-max 拦截、Body Size 溢出/欠收帧走私阻断、未开启通道越权拦截及竞态安全。
