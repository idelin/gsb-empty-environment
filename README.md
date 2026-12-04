工业 SCADA 服务端承载 OPC UA 二进制 SecureChannel（IEC 62541-6）加密会话时，分片滥用、过期 Token 滞留与 CBC 填充校验分支泄露均可能引发会话劫持或明文恢复。请为 Go 工业网关宿主编写仅依赖 Go 标准库的可导入 SecureChannel 对称保护与分片校验包。

该包需解码 12 字节消息头（类型 OPN/MSG/CLO、分片标志 F/C/A、MessageSize、SecureChannelId）、对称安全头（TokenId）与 8 字节序列头（SequenceNumber、RequestId）。依据安全策略落实 AES-128/256-CBC 与 HMAC-SHA-256 的先验签或常量时间填充校验，杜绝 CBC 填充预言侧信道；在最大分片数和总字节预算内重组连续 C 分片直至 F 结束，收到 A 中止分片时即时清空半成品状态。维护当前 Token 与续期宽限期内的上一代 Token，按规范检查 SequenceNumber 单调递增及 1024 范围内的合法回绕，拦截跨通道 Token 混用、过期 Token 重放、分片标志混排走私与内存耗尽攻击。配套 Go 单元测试验证多片重组、Token 平滑轮换、常量时间填充拒绝及重放阻断。
