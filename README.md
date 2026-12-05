高性能四层负载均衡与边界代理在终结多路径 TCP（MPTCP v1）连接时，攻击者可能注入伪造的 `MP_JOIN` 子流握手包、`ADD_ADDR` 地址通告或 `MP_FASTCLOSE` 复位包来劫持或撕裂既有主连接。需为代理内核态/用户态协议栈提供一个可嵌入的 C++17 安全校验引擎（仅依赖 C++17 标准库，内部实现 SHA-256 与 HMAC-SHA256），严格遵循 RFC 8684 规范裁决 MPTCP 选项与子流状态。

TCP 选项线格式解析与构造：面向原始 TCP 选项字节流扫描并提取 Kind=30 的 MPTCP 选项，按高 4 位 Subtype 解析并编码 `MP_CAPABLE`（Subtype 0，强制校验 Version 等于 1、Flags 中 H 位为 1 且 C 位合法，拒绝降级为已废弃的 v0 格式或未知加密算法位）、`MP_JOIN`（Subtype 1，分别支持 SYN 的 12 字节、SYN-ACK 的 16 字节与 ACK 的 24 字节三种长度形态）、`ADD_ADDR`（Subtype 3，支持 IPv4/IPv6、可选端口与尾部 8 字节截断 HMAC）、`REMOVE_ADDR`（Subtype 4）、`MP_FASTCLOSE`（Subtype 6，含 8 字节 Receiver's Key）以及 `DSS`（Subtype 2，校验数据序列映射边界）。必须拦截选项长度小于 2、越界截断、单报文混入多个互斥 `MP_CAPABLE`/`MP_JOIN` 选项等畸形构造。

密钥派生、HMAC 校验与会话绑定不变量：主连接完成 `MP_CAPABLE` 三次握手后，从双方 64 位 Sender's Key（Key-A 与 Key-B）按 RFC 8684 第 3.1 节分别计算 SHA-256，取高 32 位作为接收端 Token、低 64 位作为初始数据序列号（IDSN）。当新子流发起 `MP_JOIN` SYN 时，先按 Token 索引既有已建立的主连接，校验 Address ID 与 Backup 标志并记录客户端 32 位随机数 `R_A`；响应 `MP_JOIN` SYN-ACK 时，以 `Key-B || Key-A` 为密钥、`R_B || R_A` 为消息计算 HMAC-SHA256 并截断取高 64 位填入选项；收到 `MP_JOIN` ACK 时，以 `Key-A || Key-B` 为密钥、`R_A || R_B` 为消息计算 HMAC-SHA256 并取高 160 位（20 字节）执行常量时间比对。针对 `ADD_ADDR`，当 E 位为 0（非 Echo）时，须按 RFC 8684 第 3.4.1 节将 Address ID、IP 地址字节与大端 16 位端口（无端口则填 0）拼接后，以 `Key-Sender || Key-Receiver` 计算 HMAC-SHA256 并比对低 64 位，拒绝未带有效 HMAC 的地址注入。收到 `MP_FASTCLOSE` 时必须常量时间比对其中 64 位 Key 与本端主连接 Key 一致，防止盲目断连。

抗重放与子流配额约束：同一主连接下维护活跃子流表与挂起握手 Nonce 集合，禁止重复使用已完成的 `(R_A, R_B)` 组合重放 `MP_JOIN` ACK，限制单连接最大并发子流数与未认证挂起 `MP_JOIN` 数以防内存耗尽。任何在 `MP_CAPABLE` 未完成前到达的 `MP_JOIN` 或 `MP_FASTCLOSE` 均须无条件丢弃。

随库交付自包含单元测试，覆盖 RFC 8684 密钥派生与 Token/IDSN 计算、完整 `MP_JOIN` 三步双向 HMAC 校验、错误 HMAC/重放 ACK 拦截、`ADD_ADDR` 地址通告防伪造（含 IPv4/IPv6 及带/不带端口）、`MP_FASTCLOSE` 防盲断连以及 v0 版本降级阻断，确保 macOS C++17 下零外部依赖编译通过。
