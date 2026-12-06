IEEE 1901（HomePlug AV2）电力线骨干网由中央协调器（CCo）经 `CM_SET_KEY` 管理报文向站点（STA）分发网络加密密钥（`NEK`），并在数据帧头以 4 位密钥索引（`EKS`）与载荷序号（`PKS`）实施 AES-128-CBC 加密与防重放。请用纯 C++17 标准库实现可嵌入 AV2 链路控制层的密钥分发与帧防护状态机，供 MAC 管理与数据平面调用。

状态机按小端序编解码管理报文（`MMV`、`MMTYPE`：`CM_SET_KEY.REQ`/`CNF`、`KeyType`、`MyNonce`/`YourNonce`、`PRN`/`PMN`、54 位 `NID`、`NewEKS`、`NewKey`）与安全载荷帧（`EKS`、32 位 `PKS`、16 字节 IV、PKCS 填充密文与 HMAC-SHA256），纯 C++17 自实现 SHA-256、HMAC-SHA256、PBKDF2-SHA256（派生 `NMK` 与 `NID`）及 AES-128-CBC。

核心安全不变量：
1. `CM_SET_KEY` 双向 Nonce 与防重放：接收 `CM_SET_KEY.REQ` 须核对 `NID`、`YourNonce` 与本地挂起挑战一致且 `PRN`/`PMN` 严格递增；拒绝跨网 `NID` 注入、旧 `PRN` 重放或未认证 `CCo` 下发。
2. `EKS` 防降级：`EKS=0x0F` 表示明文，安全网激活后拒收 `EKS=0x0F` 或未装载槽位数据帧，防头篡改剥离加密。
3. `PKS` 滑动窗与旧钥清零：按 `(STA_TEI, EKS)` 跟踪 32 位 `PKS`，拦截 `0`、重复与回退；切换 `NewEKS` 确认后立即清零旧 `NEK` 与临时 `NMK`。
4. 先认证后解密与填充防预言：常量时间验 HMAC（覆盖帧头、`NID`、`EKS`、`PKS` 与密文），通过后才解密并校验 16 字节对齐与规范填充，错误返回统一拒绝码。

提交纯 C++17 代码、构建配置与单元测试，验证 `NMK`/`NID` 派生、`CM_SET_KEY` 抗重放、`EKS=0x0F` 降级阻断及旧钥清零。
