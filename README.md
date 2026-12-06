穿戴与植入式医疗设备遵循 IEEE 802.15.6（WBAN）由主密钥（`MK`）激活成对临时密钥（`PTK`），并用 AES-128-CCM 保护临床遥测与控制帧。请用纯 C++17 标准库实现可嵌入 WBAN MAC 安全子层的密钥激活与帧防护库，供媒体接入帧处理器调用。

库须编解码 WBAN MAC 头（`FrameControl` 2 位 `SecurityLevel`：`0` 无保护、`1` 仅认证、`2` 认证加密；`BAN_ID`、`SenderID`、`RecipientID`、1 字节 `LowSSN`）与 `PTK_Creation` 握手帧（128 位 `Nonce_I`/`Nonce_R` 与 `KMAC`），纯 C++17 自实现 AES-128-CMAC（派生 `PTK` 与 `KMAC`）及 AES-128-CCM（13 字节 Nonce：`SenderAddr || RecipientAddr || 32-bit SSN || NonceFlags`，32/64 位 `MIC`）。

核心安全不变量：
1. `PTK` 双向激活与防反射：严格按 `PTK_Req -> PTK_Resp(KMAC_1) -> PTK_Confirm(KMAC_2)` 推进；`KMAC` 绑定双端地址、`BAN_ID`、双方 `Nonce` 与 `SecurityLevel`，拒绝跳步、反射本端 `KMAC` 或复用 `Nonce`。
2. 32 位 `SSN` 高低位重组：帧内仅带低 8 位 `LowSSN`，接收端结合本地 24 位 `HighSSN` 重组（仅合法前向进位试探 `HighSSN + 1` 且验签通过后提交）；拦截重放、回退及 `0xFFFFFFFF` 耗尽，逼近上限强制轮换 `PTK`。
3. 防降级与 `BAN_ID` 绑定：已激活 `Level 2` 链路拒收 `Level 0`/`1` 帧；AAD 覆盖帧头与 `BAN_ID`，阻断跨网移植。
4. 常量时间校验与清零：全 `KMAC`/`MIC` 常量时间比对，断链或连错达阈值立即清零 `PTK`。

提供 C++17 源码、构建配置与单元测试，覆盖 `PTK` 激活、`LowSSN` 进位同步、降级阻断及跨 `BAN_ID` 拦截。
