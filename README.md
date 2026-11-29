为低时延 UDP 安全通信接入代理实现可导入的 Go DTLS 1.2/1.3 记录层安全解析与握手状态机包（仅使用 Go 标准库、零第三方依赖，可嵌入代理收发循环调用）：
1. 严格解析 DTLS 1.2（RFC 6347 第 4.1 节）13 字节明文记录头（ContentType、Version、2B Epoch、6B 48 位 Sequence Number、2B Length）以及 DTLS 1.3（RFC 9147 第 4 节）统一短包头（首字节 001C S L E E 位域、可选 Connection ID、8/16 位低位序列号重构与 Epoch 低 2 位恢复），拦截长度字段与实际载荷不符或非法标志位组合的记录。
2. 实现按 Epoch 严格隔离的 48 位序列号防重放滑动窗口（每个 Epoch 独立维护位图与最高序号，拒绝跨 Epoch 重放与超界旧序号），并按 RFC 6347 第 4.2.1 节实现 HelloVerifyRequest 无状态 Cookie 生成与地址绑定校验，阻断未验证源地址的握手反射放大。
3. 实现握手分片（message_seq、fragment_offset、fragment_length）重组状态机，限制单消息最大长度与未完成分片槽位上限以防内存耗尽，拦截重叠分片内容冲突、越界分片偏移以及篡改协议版本触发的 DTLS 降级攻击。
提供完整的 go test -race 单元测试，覆盖 DTLS 1.2/1.3 双格式记录解码、跨 Epoch 隔离防重放、HelloVerifyRequest Cookie 伪造与跨地址复用拦截、冲突分片拒收及并发会话安全。
