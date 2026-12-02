企业内网认证代理与文件网关在受理 HTTP Negotiate / SMB2 会话建立阶段的 RFC 4178 SPNEGO（Simple and Protected GSS-API Negotiation Mechanism）二进制令牌时，处于网络路径上的主动攻击者可在客户端发出 `NegTokenInit` 后，从 `mechTypes` 列表中删去强认证机制 OID（如 Kerberos V5 `1.2.840.113554.1.2.2`）仅保留弱机制，或者篡改 `NegTokenResp` 中的 `supportedMech` 并剥离 `mechListMIC` 签名，诱导服务端在未察觉列表被改写的情况下完成降级认证。请为该 C++17 认证网关设计一套可嵌入的纯标准库 SPNEGO 协商状态机与 DER 校验库（底层机制的 `GetMIC`/`VerifyMIC` 与令牌处理通过调用方注入的回调完成，零外部依赖）。

核心解析与安全校验约束：
1. **严格 ASN.1 DER 编解码（GSS-API 封装 + SPNEGO 选择体）**：客户端首包必须以 `APPLICATION 0`（Tag `0x60`）包裹 SPNEGO OID（`1.3.6.1.5.5.2`）后紧跟上下文标签 `[0]` 的 `NegTokenInit`（`SEQUENCE`）；后续往返报文为 `[1]` 的 `NegTokenResp`。严格执行 DER 规范：拒绝不定长编码、非最短长度编码、OID 子标识符前导 `0x80`、非规范排序或重复的上下文显式标签（`[0] mechTypes`、`[1] reqFlags`、`[2] mechToken`、`[3] mechListMIC`），以及截断或尾部残留字节。
2. **`mechTypes` 原始字节精确留存与防降级校验**：`NegTokenInit` 中 `mechTypes`（`SEQUENCE OF OBJECT IDENTIFIER`）必须非空且不含重复 OID；状态机须原样保留客户端最初提议的 `mechTypes` DER 编码字节序列作为 `mechListMIC` 的唯一计算输入，严禁在重序列化或过滤机制后用服务端改写过的列表计算 MIC。
3. **`Optimistic MechToken` 与偏好机制一致性**：当 `NegTokenInit` 携带 `[2] mechToken` 时，它只能属于 `mechTypes` 的第一个元素（客户端最偏好机制）；若服务端策略选中的不是首个机制，必须忽略该 `optimistic` 令牌并返回 `accept-incomplete` 附带 `supportedMech` 触发新一轮交换，绝不能把一种机制的初始令牌喂给另一种机制的回调。
4. **`mechListMIC` 强制完成门禁（RFC 4178 §5）**：除“客户端仅提出单一机制且无需多轮协商”之外的受保护场景，只要所选底层机制支持完整性保护（`supportsMIC=true`），或者双方选择的不是客户端首选机制，认证完成前必须收到并验证覆盖原始 `mechTypes` DER 字节的 `mechListMIC`；若对方在 `accept-completed` 阶段省略 `mechListMIC`、重复发送相互矛盾的 `supportedMech`、或 `VerifyMIC` 返回失败，状态机必须立即终止并标为 `DowngradeOrMicFailure`。

库需导出 `SpnegoAcceptor`、`SpnegoInitiator`、`NegotiationPolicy` 与详细诊断结构，配套 CMake 构建配置与零第三方依赖测试套件，覆盖正常多轮协商、首选机制回退与重协商、中间人删减 `mechTypes` 触发 `mechListMIC` 失败、剥离 `mechListMIC` 字段、`optimistic` 令牌与非首选机制错配、以及非最短 DER 长度与重复标签注入等对抗用例。
