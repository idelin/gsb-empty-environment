智能电网计量终端与主站运行 ANSI C12.22（IEEE 1703）协议，在 ACSE 应用关联层上使用定制 `EAX'` 认证加密保护 EPSEM 计量与断合闸报文，抵御篡改与重放。请用纯 C++17 标准库开发可嵌入电表协议栈与采集前置机的 C12.22 安全封装与防重放库，供 ACSE 收发引擎调用。

库须按大端序与 BER 确定性子集编解码 `calling-AP-title`、`calling-AE-qualifier`、32 位 `calling-invocation-id`、`ed-class`、`calling-authentication-value`（`key-id` 与 32 位 IV）及 `EPSEM` `Security-Mode`（`00` 明文、`01` 仅认证、`10` 认证加密）。纯 C++17 自实现 AES-128、CMAC-AES-128 及 ANSI C12.22 规范 `EAX'`（含 `CMAC'` 非标准前缀、CTR 加密与 4 字节 `MAC`）。

核心安全不变量：
1. `EAX'` 精确语义与常量时间校验：关联数据绑定完整 ACSE 头与 `Security-Mode`，`10` 模式先加密再认证；常量时间比对 4 字节 `MAC`，篡改即丢弃且绝不输出明文。
2. 32 位 `calling-invocation-id` 防重放与耗尽锁止：按 `(calling-AP-title, key-id)` 维护单调滑动窗，拒绝 `0`、重复与超窗旧包，逼近 `0xFFFFFFFF` 前强制阻断并要求密钥轮换，杜绝 Nonce 复用。
3. 防模式降级：策略要求 `10` 的会话拒收 `00`/`01` 报文，防篡改控制位降级。
4. BER 规范与密钥清零：拒绝不定长或非最短 BER 编码及尾随垃圾；撤防旧 `key-id` 立即清零密钥并拒收旧包。

交付 C++17 源码、构建脚本与单元测试，验证 `EAX'` 互操作、模式降级拦截、滑动窗重放与耗尽锁止及畸形 BER 防护。
