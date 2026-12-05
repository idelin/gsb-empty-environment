企业分支互联路由器仍广泛运行 RIPv2 动态路由，传统明文口令与 MD5 认证已无法抵御局域网内路由投毒与抓包重放。需要为路由器协议引擎开发一套可嵌入的 C++17 安全认证组件（仅依赖 C++17 标准库，内置 HMAC-SHA256 与 SHA-256 实现），严格依据 RFC 4822 落实 RIPv2 密码学认证与邻居级防重放机制。

报文线格式解析与构造：按 RFC 2453 与 RFC 4822 解析 RIPv2 UDP 520 载荷（4 字节公共头：Command、Version 必须为 2、2 字节 Must-Be-Zero，以及紧随其后的若干 20 字节 RTE 条目）。当首条 RTE 的 Address Family Identifier 为 `0xFFFF` 且 Route Tag 为 `0x0003`（Cryptographic Authentication）时，提取大端 16 位 RIP Packet Length、Key ID、Auth Data Length 与大端 32 位 Sequence Number，并校验紧接在 RIP Packet Length 偏移处的尾部认证条目：其前 4 字节须为 `0xFFFF` 与 `0x0001`，其后紧跟摘要字节。严格检查 RIP Packet Length 须为 `4 + 20 * N`（N >= 1）、不得超出输入缓冲区且 Auth Data Length 须与所选密钥算法摘要长度加 4 字节尾部头精确一致，拦截任意截断、尾随垃圾字节或伪造 RTE 数量导致的越界读取。

RFC 4822 摘要计算与安全策略不变量：摘要计算须严格遵循 RFC 4822 第 2.5 节的 Apad 规则——将尾部认证条目的摘要区临时填充为重复的 4 字节常量 `0x878FE1F3`（截取至对应哈希长度，HMAC-SHA256 为 32 字节），对从 RIP 头起至尾部认证条目末尾的完整字节串计算 HMAC-SHA256，接收端须以常量时间比对报文原始摘要。接口启用密码学认证后，必须硬性拒绝无认证报文与明文口令认证（Route Tag = `0x0002`），防止降级绕过。密钥链管理支持按接口配置多把带 Key ID、SendLifetime 与 AcceptLifetime 时间窗的密钥，发包按当前单调时钟选择有效发送密钥，收包按报文 Key ID 检索处于接受时间窗内的密钥，严禁接受已过期或尚未生效的密钥。

邻居级单调序列号抗重放：按（接口索引、源 IPv4 地址、Key ID）维护邻居最后接受的 32 位 Sequence Number 与老化时间戳。对于来自已知邻居的已认证报文，仅当其 Sequence Number 严格大于已记录值时才放行并更新；相等或更小的序列号必须作为重放丢弃（仅在邻居表项超过配置老化时间被清理后，或报文携带新 Key ID 首次建立状态时允许重新锚定）。同时当序列号达到 `0xFFFFFFFF` 边界时，发包端必须触发拒绝继续使用该 Key ID 的保护告警，避免 32 位回绕造成重放窗口敞开。

需附带独立自包含单元测试，验证 RFC 4822 Apad 填充与 HMAC-SHA256 签验一致性、明文认证与未认证报文降级阻断、密钥链双密钥重叠切换与过期淘汰、同源邻居重放拦截、多邻居隔离以及畸形 Packet Length 与 Auth Data Length 边界拒绝，在 macOS 下使用标准 C++17 工具链即可编译执行。
