5G 非 3GPP 接入认证网关通过 EAP-AKA'（RFC 5448 / 9048，EAP Type 50）执行 USIM 双向鉴权。中间人常篡改 `AKA'-Challenge` 中的 `AT_KDF` 列表诱发密钥派生降级、将 `AT_AUTN` 的 AMF 分离位清零迫使终端退回旧版 EAP-AKA、重放过期认证向量，或伪造连续 `Synchronization-Failure` 触发同步风暴。请为该网关宿主编写零第三方依赖的 C++17 EAP-AKA' 状态机与核验库，HMAC-SHA-256 与 Milenage 回调由调用方注入。

协议解码与安全约束：
1. **EAP-AKA' 帧头与属性 TLV 校验**：按大端序解码 EAP 头（`Code`、`Identifier`、`Length`、`Type == 0x32`、`Subtype` 及全零 2 字节 `Reserved`），支持 `AKA'-Challenge (1)`、`Reject (2)`、`Sync-Failure (4)`、`Identity (5)`、`Notification (12)` 与 `Client-Error (14)`；逐项解码 4 字节对齐的属性 TLV，核验总长精确匹配与填充全零，禁止 `AT_RAND`/`AT_AUTN`/`AT_MAC`/`AT_RES`/`AT_AUTS` 重复。
2. **`AT_KDF` 竞标降级与接入网名绑定**：校验非空 `AT_KDF_INPUT` 与期望服务网络策略一致，核对有序 `AT_KDF` 提议列表（KDF=1 与 KDF=2），确保选中双方最高支持版本且回显列表未经删减重排，阻断 `KdfBiddingDown`。
3. **AMF 分离位与 TS 33.102 SQN 窗口**：拆解 16 字节 `AT_AUTN`（`SQN XOR AK` 6B、`AMF` 2B、`MAC-A` 8B），强检 AMF 最高位为 1；恢复 48 位 `SQN`（`SEQ || IND`），核验 `SEQ > SEQ_MS[IND]` 且步进差不超过 `delta`，越界时返回带 `AT_AUTS` 的同步失败响应并对单会话重同步次数设硬上限。
4. **密钥派生与 `AT_MAC` 核验**：结合 `AT_KDF_INPUT` 与 `SQN XOR AK` 派生 `CK'`、`IK'`、`MK`、`K_encr`、`K_aut`、`MSK`、`EMSK`；将 `AT_MAC` 值区置零后计算整帧截断 16 字节 HMAC-SHA-256 并常量时间比对。

附带 CMake 构建配置与 C++17 测试用例，覆盖正常挑战应答、重同步恢复、`AT_KDF` 降级、AMF 清零、SQN 回退重放、重同步超限及 `AT_MAC` 篡改。
