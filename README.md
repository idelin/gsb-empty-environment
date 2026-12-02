运营商 MPLS-TE 骨干网边缘路由器通过 RSVP-TE（RFC 2205 / RFC 3209）建立显式路由标签交换路径（LSP）。如果信令守护进程对 RFC 2747 加密完整性认证或 ERO（Explicit Route Object）约束校验存在漏洞，攻击者可重放旧信令、伪造邻居发送 PathTear 撕裂业务隧道，或向 ERO 注入未授权松散跳把加密骨干流量牵引至监控节点。需要为路由器 RSVP-TE 信令模块开发一套可嵌入的 C++17 核验库，零外部依赖，在 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 下无告警编译。

线协议解码器先核验 8 字节 RSVP 公共头（Version=1、Flags、Msg Type 覆盖 Path=1/Resv=2/PathErr=3/PathTear=5/ResvTear=6/IntegrityChallenge=25/IntegrityResponse=26、16 位反码校验和、Send_TTL 与 16 位 Message Length），再逐一解析 4 字节对齐的对象（Length >= 4 且为 4 的倍数、Class-Num、C-Type）。依据 RFC 2747，凡启用认证的报文必须将 `INTEGRITY` 对象（Class 4, C-Type 1）置于公共头后的首个对象位置，且全报文禁止出现第二个 `INTEGRITY` 对象；对象内依次包含 Flags（含 Handshake 位）、2 字节保留位（须为 0）、6 字节 Key Identifier、8 字节无符号 64 位 Sequence Number 以及 32 字节 HMAC-SHA256 摘要。

摘要校验须内置纯 C++17 HMAC-SHA256：计算前将公共头 RSVP Checksum 字段与 `INTEGRITY` 摘要区清零，验证通过后再核对原报文 RSVP 16 位反码校验和；任何认证失败不得推进邻居序列号状态。序列号防重放严格实现 RFC 2747 §4.2 乱序接收窗口（记录最高已认证 64 位序列号及可配置宽度的位图窗口），当对端重启导致序列号回退时，禁止直接信任低序列号，必须通过 Challenge-Response 完整性握手（匹配随机 Challenge 令牌与有效摘要）方能重新同步基线。

在路径与会话授权层，需解析 `SESSION`、`RSVP_HOP`、`EXPLICIT_ROUTE`（Class 20，含 Strict/Loose IPv4/IPv6 子对象）与 `LABEL_REQUEST`：校验 `PathTear`/`ResvTear` 仅能由创建该 LSP 的原 `RSVP_HOP` 授权邻居发起；检查 ERO 子对象不得包含环路、重复跳或落入禁止穿越前缀黑名单的地址，且不允许将策略要求全严格跳（Strict）的隧道降级为松散跳（Loose）。

提供邻居密钥管理、LSP 状态登记与单包核验接口，配套构建脚本与离线单元测试，覆盖正常 Path/Resv 建链、INTEGRITY 位置错放与双对象走私、64 位序列号乱序窗口与重启 Challenge 握手、伪造 PathTear 拦截及 ERO 环路/越权松散跳阻断。
