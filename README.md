核心网路由器运行 OSPFv2 时，仅做传统校验和或弱口令核对难以抵御伪造 Hello、DBD 与 LSU 引发的拓扑劫持。针对路由守护进程的嵌入式集成，请用纯 C++17 标准库实现符合 RFC 7474 与 RFC 5709 的 OSPFv2 密码学认证组件，内部自行实现 SHA-256 与 HMAC-SHA-256 而无任何外部库依赖。

模块负责解析 24 字节 OSPFv2 报头（版本 2、报文类型、包长、Router ID、Area ID、AuType=2、KeyID、Auth Data Len 与 32 位密码学序列号）及尾部签名块，并识别 Options 中 L 标志开启时的 LLS（Link-Local Signaling）数据块边界。计算摘要前须将认证区填充重复 32 位 Apad 常量 0x878FE1F3，再对主报文与 LLS 整体执行 HMAC-SHA-256 校验。针对每个邻居按报文类型独立维护序列号与重启计数窗口，支持多 KeyID 有效期重叠过渡，严格拒收 AuType 降级（如 2 退化为 0 或 1）、Auth Data Len 越界、LLS 长度走私、过期密钥及序列号回退报文。通过 CMake 组织构建，配套单元测试检验多报文验签、密钥平滑切换与欺骗拦截。
