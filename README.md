楼宇自控网络运行 BACnet 网络安全层（ASHRAE 135 Clause 24）时，通过 Security Wrapper 对 NPDU/APDU 提供完整性保护、可选加密、设备级防重放与密钥集轮换。请用纯 C++17 标准库构建可嵌入 BACnet 路由器协议栈的 Clause 24 安全封装与防重放库，供网络层收发引擎调用。

库须按大端序编解码 Security Wrapper：`Control` 位域（`PayloadEncrypted`、`AuthenticationIncluded`、`DoNotUnwrap`、`DoNotDecrypt`、`DestinationSpecified`、`SourceSpecified` 等）、1 字节 `KeyRevision`、2 字节 `KeyIdentifier`、32 位 `SourceDeviceInstance`、32 位 `MessageID`、32 位 `Timestamp`、可选地址与载荷，及末尾 16 字节签名（纯 C++17 实现 HMAC-SHA256 截断 128 位与 AES-128-CBC 加解密）。

核心安全不变量：
1. 先加密后认证：HMAC 覆盖 `Control` 至密文末尾并常量时间比对；若 `PayloadEncrypted=1` 而 `AuthenticationIncluded=0`、密文非 16 字节对齐或填充字节非法，一律拒绝并防填充预言泄露。
2. 32 位 Message ID 滑动窗防重放：按 `(SourceDeviceInstance, KeyRevision)` 维护 64 位滑动位图，拒绝 `MessageID=0`、重复序号、窗口下界旧包及 `0xFFFFFFFF` 耗尽后的静默回绕（耗尽前强制要求密钥轮换）。
3. 时间窗与控制位冲突：`Timestamp` 超出双向时钟漂移窗即拒收；拦截 `DoNotDecrypt=1` 且 `PayloadEncrypted=0` 等非法控制位组合与未授权降级。
4. 单调密钥轮换：支持新旧两代 `KeyRevision` 过渡，宽限期满后永久撤防旧版并拒绝回退降级。

提供 C++17 源码、构建配置与单元测试，覆盖明文/密文封装、滑动窗乱序重放拦截、填充篡改拒绝、`MessageID` 耗尽阻断及密钥轮换防降级。
