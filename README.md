园区网汇聚路由器与分支网关之间运行 RIPv2（RFC 2453）并启用 RFC 4822 加密认证保护路由表。实际攻防中，攻击者常利用认证拖尾长度错配在签名区间外夹带未认证路由项、在路由表中插入第二个 `0xFFFF` 认证条目诱导解析歧义，或通过重放旧序列号报文与伪造 Metric=16 路由项实施路由黑洞攻击。请为路由器控制面收包协程开发一个可导入的 Go RIPv2 安全核验包，仅依赖 Go 标准库，不引入任何第三方模块。

报文解析严格校验 4 字节公共头（Command 仅接受 Request=1 或 Response=2、Version 须为 2、2 字节 Must-Be-Zero 须全为 0）及紧随其后的 20 字节 RTE（Route Table Entry）序列。依据 RFC 4822 §2.3，启用加密认证的报文首条 RTE 必须为认证头条目：Address Family Identifier 为 `0xFFFF`、Route Tag 为 `0x0003`（Cryptographic Authentication）、2 字节 `RIPv2 Packet Length`（统计公共头加上首条认证 RTE 与全部路由 RTE 的总长，不含末尾认证数据拖尾）、1 字节 `Key ID`、1 字节 `Auth Data Length`（含 4 字节 `0xFFFF/0x0001` 拖尾头与 32 字节 HMAC-SHA256 摘要，共 36 字节）以及 32 位无符号 `Sequence Number`。解析器必须强制核验：UDP 载荷总长严格等于 `RIPv2 Packet Length + Auth Data Length`、路由 RTE 数量不超过 24 条、拖尾首 4 字节精确为 `0xFFFF 0x0001`、路由 RTE 区间内禁止再次出现 `AFI=0xFFFF` 走私条目，且首条认证 RTE 中的保留位均为 0。

密码学与防重放引擎按照 RFC 4822 §3.1 实现：计算 HMAC-SHA256 前将拖尾 32 字节摘要区替换为 `Apad`（重复 `0x878FE1F3` 填充至 32 字节），结合 `Key ID` 对应密钥在有效时间窗内验证摘要（支持多 Key ID 并存平滑轮换，拒绝已过期或未生效密钥），认证失败直接丢弃且绝不更新状态。防重放按 `(邻居源 IP, Key ID)` 维护 32 位非递减序列号：允许同一邻居在极短窗口内收到相等序列号用于合法重传（或按策略开启严格递增），但严格阻断序列号倒退的重放攻击，并对序列号达到 `0xFFFFFFFF` 的密钥强制要求轮换至新 Key ID。

路由合法性过滤层还须拦截来自非授权直连邻居接口的 Response、携带非零 Must-Be-Zero 的 RTE、非法子网掩码（非连续前缀 1 位）、Metric 超出 `[1, 16]` 以及 Next Hop 不在邻居直连网段或指向本机地址的路由投毒。

导出邻居密钥环配置、策略设置与单包核验 API，并附带 `go test` 离线单元测试，覆盖正常认证与密钥轮换、`Packet Length` 尾部走私、双重 `0xFFFF` 条目拦截、`Apad` 摘要篡改、序列号回退重放及非法 Next Hop/掩码路由投毒拦截。
