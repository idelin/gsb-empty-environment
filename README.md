直流快充桩（EVSE）在支持 ISO 15118-2 即插即充（Plug & Charge）业务时，面临中间人诱导降级为明文通信、伪造车辆契约证书盗刷电费以及重放授权签名等威胁。为 Go 充电桩控制器宿主实现一个可导入的 V2G 安全协议校验包，仅使用 Go 标准库（`crypto/ecdsa`、`crypto/sha256`、`crypto/x509`、`encoding/binary` 等），完成 V2GTP 线帧解析、SDP 防降级、契约证书链核验与 GenChallenge 授权状态机。

V2GTP 二进制传输帧与 SDP 防降级：精确编解码 8 字节 V2GTP 帧头（Protocol Version `0x01`、Inverse Protocol Version 必须为 `0xFE` 互为按位取反、大端 16 位 Payload Type 如 `0x8001` EXI 载荷、`0x9000` SDP 请求、`0x9001` SDP 应答，以及大端 32 位 Payload Length）。解析器须严格校验版本反码一致性、Payload Length 与缓冲剩余字节匹配及最大帧长上限（默认 64KB 防内存放大）。针对 SDP（SECC Discovery Protocol）请求与应答（含 Security 字节 `0x00` TLS / `0x10` No-TLS 与 Transport Protocol `0x00` TCP），在强制即插即充安全策略下，任何试图协商或回落到 `0x10`（无 TLS）的 SDP 报文必须立即阻断并报告协议降级。

契约证书链、EMAID 绑定与挑战授权不变量：校验车辆在 `PaymentDetailsReq` 中提交的契约证书链（Contract Leaf -> MO Sub-CA1/Sub-CA2 -> 受信任 V2G Root），仅允许 ECDSA P-256（SECP256R1）曲线，严禁 RSA 弱密钥或自签根混入，严格检查链深上限（不超过 4 级）、有效期、BasicConstraints/KeyUsage 扩展，并从叶证书 Subject CN 中提取规范化 14–15 位 EMAID（去除连字符后按 ISO 15118 规则比对），要求其与报文声明的 `eMAID` 字段精确一致。EVSE 在 `PaymentDetailsRes` 下发 16 字节密码学随机 `GenChallenge` 并与当前 8 字节 `SessionID` 强绑定；随后车辆提交 `AuthorizationReq` 时，包内按规范计算待签摘要并调用叶证书公钥验证 ECDSA 签名，确认签名覆盖当前会话的 `GenChallenge` 与 `SessionID`。

单次消费防重放与会话隔离：每个 `GenChallenge` 在对应 `SessionID` 下仅允许成功核验一次并带有有效期超时，重复提交同一 `AuthorizationReq`、跨 `SessionID` 挪用旧签名、或在完成 `PaymentDetails` 契约验链前直接发起 `AuthorizationReq` 均须无条件拒绝。

在包内编写完备的 `go test` 单元测试，覆盖 V2GTP 帧头反码篡改与截断拦截、SDP 明文降级阻断、合法与越权 EMAID/过期/超深契约证书链校验、GenChallenge 签验闭环以及跨会话与同会话重放拦截。
