为物联网边缘网关 OSCORE 安全接入模块实现可导入的 Go CoAP 与 OSCORE（RFC 8613）协议安全验证包（仅使用 Go 标准库、零第三方依赖，供网关受限设备接入服务调用）：
1. 按 RFC 7252 解析 CoAP 4 字节固定头、Token 与 Delta/Length 扩展 Option（含 13/14 扩展编码与 0xFF Payload Marker 边界），按 RFC 8613 第 2 节解码 OSCORE Option 压缩值（Flags 位域 h/k/n、0–5 字节 Partial IV、kid context 与 kid），拦截非法保留位、超长 Partial IV（大于 5 字节）、重复 OSCORE Option 及长度越界编码。
2. 按 RFC 8613 第 5.2 与 5.4 节实现确定性 CBOR 编码构造 COSE_Encrypt0 的 external_aad（严格绑定 oscore_version=1、algorithms、request_kid、request_piv 与 Class I 选项），结合标准库 HKDF-SHA256 派生 Sender/Recipient Key 与 Common IV，按规范将 Partial IV 与 ID 填充异或构造 Nonce 并使用 AES-128-GCM 或 ChaCha20-Poly1305 完成加密保护与解密验签。
3. 按 RFC 8613 第 7.4 节实现接收端 Partial IV 防重放滑动窗口与请求-响应上下文字段绑定校验，拒绝重复或低于窗口下界的 Partial IV，阻断未绑定合法请求的伪造响应以及篡改外部未加密选项边界的中间人攻击。
提供完整的 go test -race 单元测试，覆盖合法 OSCORE 请求/响应保护与解包、external_aad 选项篡改拦截、Partial IV 重复与越界重放阻断、畸形 OSCORE Option 拒收及并发上下文安全。
