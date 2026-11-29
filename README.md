为统一目录认证安全边界网关实现可导入的 Go LDAP v3 协议严格解码与攻击拦截包（仅使用 Go 标准库、零第三方依赖，供目录代理前置解析层调用）：
1. 按 RFC 4511 第 5.1 节与 ITU-T X.690 严格子集解码 LDAPMessage（MessageID、BindRequest、SearchRequest 及 Controls），强制拒绝 ASN.1 不定长编码（0x80）、非最短长度编码（Overlong Length）、整数前导冗余零字节及外层 SEQUENCE 后的尾部残留字节，消除跨目录服务端的 BER 解析歧义走私。
2. 解析 SearchRequest 过滤表达式（and/or/not/equalityMatch/substrings/extensibleMatch）并实施防炸弹与防注入护栏：硬性限制递归嵌套深度、总节点数、子串通配段数与断言字节上限，拦截未按 RFC 4515 规范处理的 NUL 字节及恶意构造的过滤条件注入。
3. 实现 BindRequest 认证状态机与 SASL 降级防御：在未标记加密传输（TLS）的通道上拒绝明文简单绑定，按 RFC 4513 第 5.1.2 节拦截带非空 DN 却为空密码的未认证绑定绕过，并阻断客户端或中间人将 SASL 机制降级为 PLAIN 或策略黑名单机制的绑定请求。
提供完整的 go test -race 单元测试，覆盖合法 Bind/Search 报文解码、不定长与超长 BER 长度拒收、超深嵌套过滤炸弹拦截、空密码认证绕过与 SASL 降级阻断及并发安全。
