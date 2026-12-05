骨干网策略执行点（PEP）与策略决策点（PDP）通过 COPS（Common Open Policy Service，TCP 3288）下发 QoS 与安全准入决策，若缺少逐报文密码学保护，内网攻击者可伪造 DEC 决策或重放旧 DRQ 清除关键流控策略。为 PEP/PDP 控制面开发可嵌入的 C++17 协议安全库（仅依赖 C++17 标准库，内置 HMAC-SHA256 与 SHA-256），严格遵循 RFC 2748 实现二进制消息编解码、Integrity 对象校验与策略句柄防劫持状态机。

线协议与对象编解码：面向流式字节缓冲实现粘包/拆包解析与序列化，完整支持 8 字节公共头（4 位 Version 固定为 1、4 位 Flags 含 Solicited 位、8 位 Op-Code 覆盖 REQ/DEC/RPT/DRQ/SSQ/OPN/CAT/CC/KA/SSC、16 位 Client-Type、32 位 Message Length，强制 4 字节对齐且总长不得小于 8）及变长对象列表（16 位 Object Length、8 位 C-Num、8 位 C-Type 与 4 字节填充载荷）。必须解析 Handle（C-Num=1）、Context（2）、Decision（6）、Error（8）、ClientSI（9）、KA Timer（10）、PEPID（11）、Report-Type（12）、LastPDPAddr（14）及 Integrity（C-Num=16, C-Type=1：32 位 Key ID、32 位 Sequence Number 与变长 Keyed Message Digest）。拦截任意 4 字节未对齐长度、对象长度小于 4、超出报文边界或同报文出现多个 Integrity 对象的畸形帧。

Integrity 认证与单调序列号防重放不变量：开启强制完整性保护后，除未建链前被策略明确拒绝的异常报文外，所有控制消息（含 OPN、CAT、KA、REQ、DEC、DRQ 等）均须携带位于报文末尾的 Integrity 对象，否则一律作为降级攻击拒收。摘要计算范围覆盖从公共头起始至 Integrity 对象 Digest 字段之前（含 Key ID 与 Sequence Number）的全部字节，以对应 Key ID 的有效密钥计算 HMAC-SHA256 并常量时间比对，支持双密钥平滑轮换与过期密钥拒收。双向维护各自独立的 32 位单调 Sequence Number：建链阶段由 OPN 与 CAT 各自锚定初始序列号，此后每条认证通过的消息必须严格递增 1（或按配置抗重放窗口严格大于前值且禁止回退及 0xFFFFFFFF 静默回绕），任何校验失败的报文不得推进对端期望序列号。

客户端句柄与会话状态机：维护 `Closed -> Opening -> Open -> Closing` 会话状态，校验 Client-Type 绑定与 KA Timer 保活超时；针对每个由 PEP 创建的 Client-Handle 跟踪活跃生命周期，拒绝未注册 Handle 上的伪造 DEC/RPT、非关联 Client-Type 的跨业务句柄操作，以及在未收到合法 CAT 前注入的业务决策。

附带自包含单元测试集，覆盖粘包拆包与对象对齐越界拦截、HMAC-SHA256 Integrity 签验与缺失降级拒收、双向序列号重放/回退/回绕拦截、多密钥切换以及非法 Handle 注入防御，在 macOS Clang C++17 环境下零外部依赖编译通过。
