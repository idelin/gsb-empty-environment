ISO/IEC 18013-5 移动驾照（mDL）近场核验协议要求阅读器与持证人设备通过确定性 CBOR 建立加密会话，将设备参与信息与临时公钥绑定进 `SessionTranscript`，随后派生双向会话密钥并核验 `DeviceAuth`。请用纯 C++17 标准库开发可嵌入电子证照核验服务端的 mDL 会话认证引擎，供近场验证通道层调用。

引擎须内置确定性 CBOR 编解码器（支持主类型 0–6 与 Tag 24），解析 `SessionEstablishment`（`eReaderKey` 与 `data`）和 `SessionData`（`data` 与状态码 `10`/`11`/`20`）；自实现 SHA-256、HKDF-SHA-256 与 AES-256-GCM，依据注入的 ECDH 共享密钥 `Z_AB` 与 `SHA-256(CBOR(SessionTranscript))` 盐值分别按 `SKReader`/`SKDevice` 派生 32 字节密钥，并完成 `DeviceAuthentication` 的 HMAC-SHA256（`DeviceMac`）或验签回调核验。

核心安全不变量：
1. 确定性 CBOR 防走私：拒绝非最短整数编码、重复 map 键、非规范键序、不定长容器及嵌套超深载荷，阻断 `SessionTranscript` 歧义走私。
2. 12 字节 GCM IV 隔离与防重放：IV 由 8 字节方向标识（阅读器全 0、设备末尾 1）拼 4 字节大端 `counter` 构成；双方向 `counter` 从 `1` 起严格单调递增，禁止重放、乱序、跨方向反射，达 `0xFFFFFFFF` 前强制终止防 IV 复用。
3. `SessionTranscript` 绑定：`DeviceAuthentication` 必须将冻结的 `SessionTranscript`、命名空间与 `docType` 纳入 Tag 24 计算，常量时间比对拒收跨会话移植的 `DeviceMac`。
4. 终态不可逆：收到或发出状态码 `10`/`11`/`20` 后立即不可逆关闭会话并清零 `SKReader`/`SKDevice`/`Z_AB`，拒收后续 `SessionData`。

提供 C++17 源码、构建脚本与单元测试，验证会话建立与 `DeviceMac`、非规范 CBOR 拒绝、GCM 计数器/反射阻断及终态密钥销毁。
