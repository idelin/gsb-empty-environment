工业传感网边界路由器在维护 RPL（RFC 6550）DODAG 拓扑时，常面临伪造低 Rank 的 DIO 黑洞攻击与旧 DAO 重放导致的路由环路。请为低功耗协议栈宿主实现可嵌入的 C++17 RPL 安全控制报文防护库，仅使用标准库并内置 AES-128-CCM* 运算，不依赖第三方库。

库须支持 ICMPv6 Type=155 的安全模式 DIS、DIO、DAO 与 CC（Consistency Check，Code 0x80–0x8A）帧，解码安全段中的 T 标志位（计数器/时间戳模式）、Algorithm、KIM（Key Identifier Mode）、LVL（安全级别 0–7）、32 位 Counter 及变长 Key Identifier。依据 LVL 完成 MAC-32/64 完整性校验与载荷解密，并将 ICMPv6 首部与安全段头作为 AAD 参与认证。实现基于 CC 报文 R 标志的挑战-应答一致性校验，仅在 Nonce 匹配且验签通过后允许重置邻居计数器；阻断 LVL 降级、T 位模式混淆、DODAG Version/Rank/DTSN 篡改、计数器回绕重放与跨实例密钥串用。代码以 CMake 管理并附单元测试，验证合法拓扑维护、CC 失步恢复与伪造 Rank 拦截。
