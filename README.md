下一代车载中央计算网关在转发 CAN XL（最高 2048 字节载荷）总线帧时，需按 CiA 613-2 CANsec 规范对关键域控报文执行密码学认证与抗重放保护，抵御总线监听后的帧重放、安全头剥离降级以及安全通道号混淆攻击。请为该 C++17 车载网关宿主提供可嵌入的 CANsec 帧校验与状态管理库。

帧格式与安全上下文：CAN XL 帧元数据包含 11 位 `PriorityID`、8 位 `SDT`（Service Data Unit Type，CANsec 保护帧固定标识值）、8 位 `VCID`（虚拟 CAN 通道号）、32 位 `AF`（验收字段）与 11 位 `DLC`（实际字节长 `DLC + 1`，范围 1..2048）。当进入 CANsec 处理路径时，载荷头部为定长 `CANsec Header`：含版本与密码套件位域、`CipherMode`（仅认证 AUTH-ONLY 或加密认证 AUTH-ENC）、`SC`（安全通道存在标志）、32 位 `SCI`（Secure Channel Identifier）与 32 位 `PN`（Packet Number）新鲜度计数，末尾附带 16 字节认证标签（`AuthTag`，基于 AES-GCM 或调用方注入的 AEAD 原语）。

安全不变量与拦截策略：1）防剥离与通道绑定：针对策略表中已启用 CANsec 的 `(VCID, PriorityID, AF)` 组合，若收到 `SDT` 非 CANsec 标识的明文帧或 `CipherMode` 低于通道最低安全等级（例如要求加密认证却收到仅认证帧），立即拒收并标记降级告警；2）AAD 完整绑定：认证附加数据必须覆盖 `PriorityID`、`VCID`、`AF`、`DLC` 与整个 `CANsec Header`，阻止攻击者将合法帧的载荷与标签嫁接到另一 `VCID` 或 `PriorityID` 上；3）抗重放滑动窗口与耗尽保护：按 `SCI` 维护 64 帧或可配置宽度的抗重放位图窗口与最高已认证 `PN`，拒绝 `PN == 0`、窗口内重复 `PN` 以及落后于窗口下界的旧帧；当 `PN` 达到 `0xFFFFFFFF` 耗尽阈值时强制锁定该安全关联（SA），禁止静默回绕至 0 复用 nonce，必须通过显式密钥轮换切换至新 `AN`（Association Number）后才恢复；4）长度边界：验证载荷总长不少于安全头与标签之和，避免截断帧触发越界读。

代码以纯 C++17 实现，不依赖外部库，在 macOS 下可干净编译，自包含测试需覆盖跨 VCID 嫁接拦截、明文降级拒收、滑动窗口乱序与重放检测、PN 耗尽锁定及 SA 轮换。
