电子不停车收费（ETC）标准 CEN DSRC（ISO 14906 与 EN 15509）要求路侧单元（RSE）与车载单元（OBE）在通行窗口内完成按 `OBU_ID` 分散密钥派生、双向 `AccessCredentials` 核验与收费 `Authenticator` 保护，抵御克隆与重放逃费。请用纯 C++17 标准库实现可嵌入 RSE 网关与 OBE 固件栈的 EN 15509 认证库，供 DSRC 应用交易层调用。

库按大端序编解码 DSRC APDU 帧（`EID`、`ActionType`：`GetStamped`/`SetMMI`/`TransferChannel`、8 字节 `OBU_ID`、2 字节 `KeyRef`、4 字节 `RndRSE`、32 位 `TransactionCounter`、变长属性载荷与 4 字节 `Authenticator`），纯 C++17 自实现 AES-128、AES-128-CMAC 及密钥分散（由 `MasterKey`/`OBU_ID`/`KeyRef` 派生每车独立 `AccessKey` 与 `AuthKey`）。

核心安全不变量：
1. `AccessCredentials` 前置门禁与防反射：未通过 `GetStamped` 的 `RndRSE` 校验前禁止扣费写入；凭证绑定 `OBU_ID`/`KeyRef`/`RndRSE` 与方向标签，常量时间比对并拦截本端凭证反射。
2. 32 位计数器防重放与耗尽锁止：按 `(OBU_ID, KeyRef)` 维护严格递增 `TransactionCounter`，拒收 `0`、重复、回退及超跨度旧包，逼近 `0xFFFFFFFF` 前锁止该 `KeyRef` 要求换钥。
3. `Authenticator` 全帧绑定：MAC 覆盖协议版本、`EID`、`OBU_ID`、`TransactionCounter`、属性字节与 `RndRSE`，拒绝尾随冗余、截断或篡改 `KeyRef` 降级明文。
4. 熔断与密钥清零：同一 `OBU_ID` 连错达阈值冻结会话；结束或吊销 `KeyRef` 立即清零 `AccessKey`/`AuthKey`。

附 C++17 源码、构建脚本与单元测试，覆盖密钥分散、防反射、计数器重放与耗尽锁止及连错熔断。
