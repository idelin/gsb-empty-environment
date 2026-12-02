骨干网核心路由器在多跳链路启用 BFD（Bidirectional Forwarding Detection，RFC 5880）毫秒级保活时，若数据面收包路径对认证段序列号回绕或 Poll/Final 标志校验不严，攻击者可伪造 AdminDown 或极小 Detect Mult 报文瞬间震荡全网路由。需要为路由器转发引擎开发一套嵌入数据面的 C++17 BFDv1 协议核验库，不引入第三方依赖，确保在 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 下无告警通过编译。

报文按网络字节序解析 24 字节定长头：第 0 字节为 Vers（须为 1）与 Diag（5 bit）；第 1 字节为 Sta（2 bit：AdminDown=0、Down=1、Init=2、Up=3）及 P/F/C/A/D/M 标志位；随后依次为 Detect Mult、Length（至少 24 字节，含认证段时须严格等于 24 加上 Auth Len 且不得超过 UDP 载荷）、My Discriminator、Your Discriminator、Desired Min TX Interval、Required Min RX Interval 与 Required Min Echo RX Interval。必须拦截以下异常：M 位为 1（单播会话禁止多点位）、Detect Mult 为 0、My Discriminator 为 0、P 位与 F 位同时置位，以及会话已处于 Init/Up 状态却携带 Your Discriminator=0 的畸形包。

认证与状态机模块须实现 RFC 5880 §6.7.4 的 Keyed SHA-1（Auth Type 4）与 Meticulous Keyed SHA-1（Auth Type 5，28 字节认证段：Auth Type、Auth Len=28、Auth Key ID、Reserved=0、32 位 Sequence Number 及 20 字节摘要）。核验摘要时须先将报文中 20 字节摘要区替换为对应密钥（右侧补零至 20 字节）再在库内自实现 SHA-1 计算比对；支持多 Key ID 平滑轮换窗口，认证失败必须直接丢弃且不得更新会话状态或本地期望序列号。序列号防重放按模 2^32 无符号环形空间判定：Meticulous 模式下新序列号必须严格落在 `(RcvAuthSeq, RcvAuthSeq + 3 * DetectMult]`，非 Meticulous 模式允许等于 `RcvAuthSeq` 而在回绕边界 `[0xFFFFFFFE, 0x00000002]` 须精确处理无符号回绕；收到未发起 Poll 对应的孤立 Final 位、或试图通过降级 Required Min RX 触发频繁超时的越界参数时拒绝协商。

对外暴露会话注册、密钥环管理与单包核验接口，返回明确错误码与新状态。随库提供完备的离线单元测试与 CMake 构建脚本，验证正常 Down→Init→Up 握手、密钥平滑切换、序列号跨 `0xFFFFFFFF` 回绕、重放拦截、伪造 AdminDown 阻断及 Poll/Final 冲突拒绝。
