高清数字内容保护协议 HDCP 2.3 经由三阶段握手——认证密钥交换（`AKE`）、近场局部性校验（`LC`）与会话密钥交换（`SKE`）——结合二进制吊销消息（`SRM`）实现发送端与接收端强双向认证。请用纯 C++17 标准库实现可嵌入媒体内容保护栈的 HDCP 2.3 认证与 SRM 引擎，供链路握手控制器调用。

引擎须按大端序编解码 `AKE_Init`（64 位 `r_tx`、`TxCaps`）、`AKE_Send_Cert`（40 位 `ReceiverID`、设备证书、`r_rx`、`RxCaps`）、`AKE_No_Stored_km`/`AKE_Stored_km`、`AKE_Send_H_prime`（`H'`）、`LC_Init`（`r_n`）、`LC_Send_L_prime`（`L'`）、`SKE_Send_Eks`（加密 `ks` 与 `r_iv`），及 `SRM` v2 头（`SRM_ID=0x91`、`SRM_Version`、多代 `VRL` 吊销列表）。纯 C++17 自实现 SHA-256、HMAC-SHA256、AES-128-CTR（派生 `dkey0`/`dkey1`/`dkey2` 与 `kd`），非对称验签经注入回调完成。

核心认证不变量：
1. 三阶段单向序与能力绑定：严格按 `AKE -> LC -> SKE -> AUTHENTICATED` 推进，禁止跳步；`H'` 绑定 `r_tx`/`r_rx`/`TxCaps`/`RxCaps` 与 `kd`，常量时间比对防能力降级。
2. `LC` 20ms 时间窗与熔断：`LC_Send_L_prime` 须在注入时钟 20ms 内返回且 `L'` 常量时间匹配；超时或累计失败达 1024 次立即中止握手并清零 `km`/`kd`。
3. `SRM` 吊销与防回滚：新 `SRM` 须验签通过且 `SRM_Version` 严格递增；`ReceiverID` 命中吊销表立即不可逆拒绝。
4. `ks` 隔离与清零：仅三阶段全通过才导出 `ks`/`r_iv`，任一失败或重初始化立即销毁派生密钥。

交付 C++17 源码、构建脚本与单元测试，涵盖完整 `AKE-LC-SKE`、能力篡改拦截、`LC` 超时熔断及 `SRM` 吊销防回滚。
