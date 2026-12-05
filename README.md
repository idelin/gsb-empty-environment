智能制造车间 PLC 通信防火墙与工控网关需要深度校验 S7commPlus（协议标识 `0x72`）会话，防止内网攻击者重放合法的启停控制指令、绕过会话认证直接发送功能写请求，或将受保护会话恶意降级回无认证的传统 S7comm（`0x32`）协议。请为工控安全网关编写可嵌入的 C++17 协议认证与状态机引擎（仅使用 C++17 标准库，内部实现 HMAC-SHA256 与 AES-128-CMAC）。

多层工业线协议解帧：面向 TCP 字节流按顺序解析三层封装：TPKT 头（RFC 1006，Version 固定 `0x03`、Reserved `0x00`、大端 16 位总长）、COTP DT-Data 头（ISO 8073，LI 长度、PDU Type `0xF0`、TPDU-NR 与 EOT 分段结束标志，支持多段 COTP 重组并限制最大重组长度防内存耗尽），以及 S7commPlus PDU（首字节 Protocol ID `0x72`、Version `0x01`/`0x02`/`0x03`、大端 16 位 Data Length、紧随其后的 Opcode/Function Code/Session ID/Sequence Number 与尾部 Protocol ID `0x72` + Version + 2 字节 Integrity Length + Integrity Part 认证尾）。必须严格检查 TPKT/COTP/S7commPlus 三层长度嵌套一致性，拦截任意截断、尾随冗余数据或跨段重组超限。

会话防降级与挑战-响应合法性绑定：当策略将目标 PLC 通道标记为 S7commPlus 强制保护模式时，若网关在同一连接或新连接上截获 Protocol ID 为 `0x32` 的传统明文 S7comm 报文，或收到 Version 低于配置最低安全版本（如强制要求 v3 完整性保护却发来无 Integrity Part 的 v1）的帧，必须立即触发防降级阻断并终止会话。合法会话必须按状态机严格经历 `Init -> ChallengeIssued -> Authenticated -> Closed`：客户端发起 CreateObject 会话建链请求后，服务端/验证模型生成 20 字节随机 `ServerSessionChallenge` 与唯一 32 位 `SessionID`；客户端必须提交包含 `Legitimation` 证明的请求，其证明值以预共享设备密钥经 HMAC-SHA256 绑定 `SessionID || ServerSessionChallenge || ClientNonce || AccessLevel` 计算生成。认证未完成前，任何变量读写（Read/Write Var）或 PLC 控制操作均须无条件拦截。

逐包完整性与单调防重放不变量：会话进入 `Authenticated` 态后，由基础会话密钥派生出方向隔离的完整性密钥 `K_c2s` 与 `K_s2c`。每条 S7commPlus 请求与响应均须携带 32 字节（或 16 字节 AES-128-CMAC）Integrity Part，计算范围覆盖除 Integrity Part 自身外从 S7commPlus 头起始的全部字节以及当前 32 位单调 `IntegrityCounter` 与方向字节，收端以常量时间核验。两端各自维护严格递增的接收计数器，拒绝任何计数器回退、重复、跨步超过窗口或携带非本会话 `SessionID` 的注入帧；连续三次完整性校验失败自动吊销会话并清除派生密钥。

附带自包含单元测试，验证 TPKT/COTP 多片重组与长度越界拦截、传统 `0x32` S7comm 协议降级阻断、挑战-响应认证与未认证写操作拦截、双向隔离密钥与单调计数器防重放及连续错包会话吊销，在 macOS Clang C++17 下零外部依赖一键编译通过。
