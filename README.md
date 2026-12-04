IPv6 通信对端节点（CN）处理移动节点（MN）发来的 Binding Update 时，若未严格落实 RFC 6275 返回可达性流程（RRP），路径外攻击者便可伪造转交地址（CoA）劫持目标流量。面向 Go 网络协议栈宿主的直接导入，请用纯 Go 标准库实现零外部依赖的 Mobile IPv6 RRP 与绑定认证包。

实现须解析 IPv6 Mobility Header（Next Header=135，涵盖 HoTI、CoTI、HoT、CoT、BU、BA 报文类型及移动选项），基于本地密钥 Kcn 与滚动 Nonce 表派生 Home/Care-of Keygen Token（HMAC-SHA-256/SHA-1 截断 64 位），并在接收 BU 时组合双方 Token 生成绑定管理密钥 Kbm，校验覆盖 CoA、CN 地址与 BU 报文的 Binding Authorization Data 认证选项。严格追踪 Nonce 索引生命周期、Home/Care-of Cookie 绑定及模 65536 序列号偏序，拒收伪造 CoA 重定向、过期 Nonce 重放、跳过双路径验证的越权绑定以及序列号回退报文。通过 Go 单元测试检验完整 RRP 握手、Nonce 轮换过渡与路径外劫持拦截。
