智能家居中枢网关在与门锁、安防传感器通信时运行 Z-Wave Security 2（S2）协议，无线信道丢包易引发单播预协商随机数（SPAN）失步，而攻击者常利用失步重同步流程实施 Nonce 重放、跨网络帧反射或安全等级降级。需为网关无线协议栈实现一套可嵌入的 C++17 S2 安全层状态机库（仅依赖 C++17 标准库，自实现 AES-128-ECB、AES-128-CCM 与 AES-128-CTR-DRBG）。

S2 二进制帧解析与 AAD 构造：面向 Z-Wave Command Class `0x9F`（COMMAND_CLASS_SECURITY_2）实现完整编码与解析，覆盖 `S2_NONCE_GET`（0x01，含 1 字节 Sequence Number）、`S2_NONCE_REPORT`（0x02，含 Sequence Number、Flags 位图中的 SOS 与 MOS 标志、可选 16 字节 Receiver Entropy `REI`）以及 `S2_MESSAGE_ENCAPSULATION`（0x03，含 Sequence Number、Extensions/Encrypted Extensions 标志位、变长扩展链表与末尾 AES-128-CCM 密文及 8 字节 MIC）。扩展链解析须严格校验每个 Extension 的 Length >= 2、Critical 标志与 More-to-Follow 标志，遇到未知且 Critical=1 的扩展必须拒绝整帧。AES-128-CCM 的 13 字节 Nonce 取当前 SPAN 前 13 字节，关联数据 AAD 严格按 Z-Wave S2 规范顺序拼接发送方 NodeID、接收方 NodeID、4 字节 HomeID、大端 16 位封装总长、Sequence Number、Flags 及全部明文 Extensions，彻底绑定网络与端点身份。

SPAN 状态机与失步恢复不变量：每个对端节点维护独立安全上下文（含网络密钥派生的 `K_CCM` 与 `K_Personalization`、状态 `NO_SPAN / LOCAL_EI / SPAN_ESTABLISHED`、单调 DRBG 实例与最近已接受 Sequence Number）。首次通信或收到对端带 SOS=1 的 `S2_NONCE_REPORT` 时，发送端生成 16 字节 Sender Entropy `SEI`，以 `SEI || REI` 与 `K_Personalization` 实例化 AES-128-CTR-DRBG 生成初始 SPAN，并在首条 `S2_MESSAGE_ENCAPSULATION` 中携带 Type=1（SPAN）明文扩展传出 `SEI`。后续正常单播帧每次收发按步进推进 DRBG 产出新 SPAN，严禁对同一 SPAN 加密超过一条消息。接收端解密时若 SPAN 失步（认证失败），最多允许向前尝试固定小步数（默认 5 步）的投机同步以容忍无线丢包，仅在某步 CCM 标签常量时间校验通过时才提交该步状态；若仍失败，则保持原 DRBG 不变，回发带全新 `REI` 且 SOS=1 的 `S2_NONCE_REPORT`，并严格限制单次 `REI` 只能被消费一次，防止攻击者反复重放旧 `S2_NONCE_REPORT` 强迫重用 Nonce。

抗重放与安全等级隔离：必须拦截重复 Sequence Number（模 256 重复窗口）、源/目的 NodeID 反射帧（`Sender == Receiver`）、未加密业务命令绕过 S2 封装（降级攻击）以及不同安全类密钥（S2 Access Control 与 S2 Unauthenticated）之间的跨类解包。

提供自包含单元测试集，验证 AES-128-CCM 与 CTR-DRBG 测试向量、完整 SPAN 建立与多帧连续步进、丢包场景下的有限步投机同步、失步 SOS 恢复与旧 `REI` 重放拦截、Critical 未知扩展拒收及反射/降级攻击防御，在 macOS Clang C++17 下零外部依赖编译通过。
