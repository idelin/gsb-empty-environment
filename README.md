多站点 SD-WAN 映射服务器（Map-Server）通过 LISP 控制面（RFC 9300 / RFC 9301）接收各分支边界路由器（xTR）上报的 EID-to-RLOC 路由映射。当不同租户共享同一映射基础设施时，如果 Map-Server 仅验证消息摘要合法而不核对站点 EID 前缀归属、或放任 Nonce 重放与主机位非零前缀注册，失陷的分支节点就能向全局映射库注入超网前缀或他人网段，把全网流量劫持到恶意 RLOC。请为映射服务器控制面编写一个可导入的 Go LISP 安全核验包，零外部依赖，仅用 Go 标准库实现。

报文解析器按网络字节序解码 UDP 4342 载荷中的 `Map-Register`（Type=3）与 `Map-Notify`（Type=4）：首 4 字节包含 4 位 Type、P（Proxy-Map-Reply）/I/R/M（Want-Map-Notify）标志与保留位（须为 0）、1 字节 Record Count；随后为 64 位 Nonce、16 位 Key ID（支持 HMAC-SHA-256-128 Algorithm ID=2 与 HMAC-SHA-1-96 拒绝降级策略）、16 位 Auth Data Length 及对应长度的 Authentication Data；其后紧跟严格等于 `Record Count` 条的 EID-to-RLOC Record（32 位 Record TTL、Locator Count、EID Mask-Len、ACT/A 标志、16 位 Map-Version、AFI=1 IPv4 或 AFI=2 IPv6 的 EID Prefix，以及 `Locator Count` 条含 Priority/Weight/M-Priority/M-Weight/L/p/R 标志与 AFI+RLOC 地址的定位器记录）。任何记录截断、尾部多余字节、Mask-Len 超过 32/128、或 EID Prefix 在 Mask-Len 之外主机位非零的畸形前缀均须拦截。

认证与防重放引擎按站点配置表核验 HMAC-SHA-256-128：计算摘要前将 Authentication Data 区域清零，覆盖完整 `Map-Register` 报文并与原始摘要常量时间比对，拒绝未授权降级到弱 Key Algorithm（如 None=0 或 SHA-1=1）；以站点 ID 为维度维护 64 位 Nonce 防重放窗口，拦截历史 Nonce 重放与过时注册覆盖。

跨租户前缀防劫持引擎须严格核对：1）报文中每一条 EID Prefix 都必须完全包含在该认证站点被授权的 CIDR 前缀白名单之内（允许精确匹配或更长子网，严禁注册超网或跨租户前缀）；2）检查 `P=1`（代理应答）与 `Merge` 语义标志不得超出该站点策略许可；3）校验每条 RLOC 均落在合法公网/骨干定位器白名单内，阻断将环回、多播或内部管理网段注册为 RLOC 的反射与内网探测攻击。

导出站点策略注册、密钥管理与报文核验 Go 接口，提供完整离线 `go test` 测试套件，覆盖合法 IPv4/IPv6 注册与多 Locator 校验、HMAC 篡改与弱算法降级阻断、主机位非零与越权超网 EID 劫持拦截、Nonce 重放检测及非法 RLOC 过滤。
