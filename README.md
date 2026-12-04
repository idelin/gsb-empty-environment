边界路由器承载 BGP 会话启用 TCP-AO（RFC 5925/5926）替代旧 TCP-MD5 后，常因 32 位序列号回绕错判、伪造 RST/SYN 注入或 TCP 选项走私导致对等连接震荡。为网络协议栈宿主实现可嵌入的 C++17 TCP-AO 认证库，仅依赖标准库并内置 RFC 5926 规定的 HMAC-SHA-1-96、AES-128-CMAC-96 及 KDF 派生逻辑，不引入第三方包。

该库须解析原始 IPv4/IPv6 伪首部与 TCP 报头中的 TCP-AO 选项（Kind=29、Length>=16、KeyID、RNextKeyID、MAC），按 MKT（Master Key Tuple）策略决定其余 TCP 选项是否纳入摘要范围，并在验签前置零 MAC 字段与 TCP 校验和。依据握手双方 ISN 派生 Send_SYN、Recv_SYN、Send_Other、Recv_Other 流量密钥，追踪 32 位 SNE 扩展计数以正确判定乱序分段跨越 2^32 边界时的归属；依据 RNextKeyID 完成平滑密钥轮换，拦截无匹配 MKT、MAC 不符、长度截断、选项走私、伪造 RST 及 SNE 回退重放。工程含头文件、源码与 CMake 配置，并用单元测试验证握手派生、跨回绕乱序验签、热轮换与各类伪造阻断。
