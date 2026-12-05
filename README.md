自治系统内部网关路由器在交换 EIGRP（IP 协议号 88）控制报文时，需要防止链路攻击者伪造 Goodbye/Hello 或带伪造 Init 标志的 Update 报文重置合法邻接关系。请为路由器控制面实现可嵌入的 C++17 标准库组件（零第三方依赖，内置 SHA-256 与 HMAC-SHA256），按照 RFC 7868 规范完成 EIGRP 报文解析、HMAC-SHA256 认证 TLV 校验及邻接防撕裂状态机。

线协议解析与校验和规则：解析 20 字节 EIGRP 固定头（Version 必须为 2、Opcode 含 Update/Request/Query/Reply/Hello/SIA-Query/SIA-Reply、16 位反码校验和、32 位 Flags 含 Init/CR/RS/EOT、32 位 Sequence、32 位 Ack、16 位 Virtual Router ID、16 位 Autonomous System Number），以及后续变长 TLV 序列（大端 16 位 Type、大端 16 位 Length、Value）。解析器须校验整个报文的 IP 反码校验和、确保每个 TLV 的 Length 至少为 4 且总长精确对齐报文末尾，严禁存在嵌套越界或重复出现多个 Authentication TLV（Type `0x0002`）。

HMAC-SHA256 认证与防降级约束：支持解析与生成 Type `0x0002` Authentication TLV（含 Auth Type、Key Size、Key ID、Key Sequence 及认证摘要字段）。强制开启 SHA-256 认证模式（Auth Type = 3）时，必须拒绝无认证 TLV 或降级为传统 MD5（Auth Type = 2）的报文。摘要计算输入严格覆盖归零校验和字段后的 EIGRP 头部与全部 TLV（认证 TLV 内摘要区清零）、以及调用方传入的源 IP 地址（IPv4 4 字节或 IPv6 16 字节）与自治系统号绑定域，收包端按 Key ID 在本地密钥链中匹配有效时间窗内的密钥并执行常量时间摘要比对。只有认证通过后，报文内的 K-Values、Hold Time、Goodbye 参数与路由更新才允许进入状态机。

邻接安全与防撕裂状态机：按（源地址、AS Number、Virtual Router ID）维护邻居上下文，跟踪 Pending -> Up 邻接状态、当前已确认序列号与 CR（Conditional Receive）模式序列号。未认证通过的任何报文不得刷新 Hold Timer，也不得触发邻居建立或重置；针对已处于 Up 态的合法邻居，收到带 Init 标志的 Update 或携带 Goodbye 通知的 Hello 时，必须核验其认证有效且 Sequence/Ack 符合预期推进规则，拒绝过期重放报文或源地址伪造报文导致的邻接震荡。同时校验发包端与收包端 K-Values（K1–K6）及 AS 号精确一致，不匹配时拒绝建立邻接并记录明确拒绝原因。

项目内包含完备的自包含单元测试，覆盖合法/篡改 EIGRP 报文校验和与 HMAC-SHA256 签验、MD5 认证降级拦截、重复认证 TLV 与截断 TLV 边界拒收、伪造 Goodbye/Init 重放防邻居撕裂以及多密钥轮换场景，在 macOS 下可直接以 C++17 编译运行通过。
