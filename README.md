高安全消息中间件在 TLS 传输层之上采用 SCRAM-SHA-256-PLUS（RFC 7677 / RFC 5802）执行口令挑战响应与通道绑定认证。请为 C++17 服务端与客户端通信层实现可嵌入的认证状态机库，零第三方依赖，密码学哈希与 HMAC 可由标准实现或调用方注入，负责四步消息解析、通道绑定一致性校验与身份防降级。

协议报文规格：遵循 RFC 5802 属性-值逗号分隔语法。`client-first-message` 由 GS2 头部（`p=<cb-name>,[a=<authzid>],`、`y,[a=<authzid>],` 或 `n,[a=<authzid>],`）拼接 `client-first-message-bare`（`n=<saslname>,r=<c-nonce>`）组成，支持 `=2C` 与 `=3D` 转义；`server-first-message` 包含扩展随机数 `r=<c-nonce><s-nonce>`、Base64 盐值 `s=` 与迭代次数 `i=`；`client-final-message` 包含 `c=base64(gs2-header || cbind-data)`、`r=` 与 `p=<ClientProof>`；`server-final-message` 返回 `v=<ServerSignature>` 或 `e=<error>`。

攻击模型与拦截不变量：中间人常通过剥离服务端通告的 `-PLUS` 机制迫使客户端发送 GS2 标志 `y` 发起降级攻击，或篡改 `c=` 通道绑定载荷绕过 TLS 绑定，或注入低迭代次数 `i`、重复属性、未转义控制字符及非规范化用户名制造认证混淆。库必须落实：当服务端支持通道绑定而客户端发来 `y` 标志时，服务端必须以 `server-does-support-channel-binding` 拒绝（阻断降级）；严格核对 `c=` 解码后的 GS2 头前缀与 `client-first` 完全一致且后半段与当前会话 `tls-exporter` 绑定值精确匹配；服务端与客户端须强制校验最小迭代次数下限（如 >= 4096）与服务端随机数前缀等于客户端 `c-nonce` 且具备足够熵长；实现必要的 SASLPrep 字符映射与禁止字符过滤，恒定时间比对 `ClientProof` 与 `ServerSignature`。

边界与测试要求：覆盖转义字符还原、非法属性顺序、未知必需扩展 `m=` 拒绝、重复键值与截断 Base64；通过单元测试验证完整 PLUS 双向认证、降级标志 `y` 拦截、通道绑定篡改失败、低迭代数拒绝及 `ServerSignature` 伪造检测。
