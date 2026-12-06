智能电网电力线规范 ITU-T G.9903（G3-PLC）在共享电力线上采用辅助安全头与 `AES-128-CCM*` 保护 MAC 控制帧及 6LoWPAN 抄表载荷，并借 1 字节 `KeyIndex`（`0x00`/`0x01` 双 GMK 槽）实现平滑轮换。请用纯 C++17 标准库编写可嵌入 G3-PLC 协调器与电表协议栈的链路安全引擎，供 MAC 收发调度层调用。

引擎按小端序编解码 MAC 头（`FrameControl` 含 `SecurityEnabled`、`PAN_ID`、短/64 位扩展地址）及辅助安全头（3 位 `SecurityLevel`：`0x05` `ENC-MIC-32`、`0x06` `ENC-MIC-64`、`0x07` `ENC-MIC-128`，32 位 `FrameCounter`，`KeyIndex`），纯 C++17 自实现 AES-128 与 `AES-128-CCM*`（13 字节 Nonce：`ExtendedSrcAddr || FrameCounter || SecurityLevel`）。

核心安全不变量：
1. 防级别降级与保留位拦截：要求 `SecurityLevel >= 0x05` 的网络拒收 `SecurityEnabled=0`、明文 `0x00` 或无加密帧，拦截非零保留位与未激活 `KeyIndex`。
2. 32 位 `FrameCounter` 防重放与耗尽锁止：按 `(ExtendedSrcAddr, KeyIndex)` 维护 64 位滑动位图，拒收重复、超窗旧帧及 `0xFFFFFFFF` 保留上限；发送端逼近上限强制阻断，防 Nonce 复用。
3. 双槽 `GMK` 轮换不可回退：新 `KeyIndex` 激活后仅过渡窗内收旧槽帧；收到新槽认证首帧且宽限期满即清零旧 `GMK` 并永久拒收旧槽。
4. `PAN_ID` 绑定与常量时间验签：AAD 覆盖完整 MAC 头、`PAN_ID` 与辅助头，先常量时间验 `MIC` 再解明文，失败不推进窗口。

提供 C++17 源码、构建配置与单元测试，覆盖 `CCM*` 加解密、降级拦截、滑动窗重放与 `0xFFFFFFFF` 锁止及双槽 `GMK` 清零。
