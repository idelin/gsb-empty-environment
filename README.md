边界路由器数据面宿主在运行 WCCPv2（Web Cache Communication Protocol v2）将业务流量透明重定向至缓存集群时，若未严格校验控制面消息认证、服务组标识与单调接收号，局域网攻击者可伪造 `HERE_I_AM` 或 `REDIRECT_ASSIGN` 报文将全网流量劫持至恶意节点。请为该 C++17 路由控制宿主实现可嵌入的 WCCPv2 安全状态机与认证校验组件。

线协议二进制格式：每条 WCCPv2 报文由 8 字节公共头（`MessageType`：`HERE_I_AM`/`I_SEE_YOU`/`REDIRECT_ASSIGN`/`REMOVAL_QUERY`、`Version=0x0200`、16 位总载荷长 `Length`）及若干 TLV 组件构成，核心组件涵盖 `Security Info`（类型 0：选项 `WCCP2_NO_SECURITY` 或 `WCCP2_SHA256_SECURITY` / 兼容选项及认证摘要）、`Service Info`（类型 1：标准/动态服务号、协议与端口掩码）、`Router Identity`（类型 2：路由 IP 与 32 位 `Receive ID`）、`Web-Cache Identity`（类型 3：缓存节点 IP、哈希修订与权值）、`Router View Info`（类型 4：成员视图 `Change Number`）与 `Assignment Info`（类型 6：256 桶位图或掩码分配表）。

安全不变量与防护约束：1）防认证剥离与降级：针对启用安全选项的服务组，收到 `WCCP2_NO_SECURITY` 或缺失 `Security Info` 组件的报文必须直接拒收；计算并比对认证摘要时须先将报文内摘要域清零再对整帧执行内置 HMAC-SHA256（常量时间比对），防止局部组件篡改；2）`Receive ID` 与 `Change Number` 单调抗重放：路由器为每个合法缓存节点维护严格递增的 32 位 `Receive ID`（含无符号 32 位回绕窗口判定），缓存节点提交的 `HERE_I_AM` 与 `REDIRECT_ASSIGN` 必须精准回显当前有效 `Receive ID` 与最新视图 `Change Number`，拒绝旧 `Receive ID` 重放与跨节点借用；3）重定向分配合法性校验：`REDIRECT_ASSIGN` 仅允许由当前活跃成员视图中指定的首节点（Designated Web-Cache）发起，且 256 桶映射中每个槽位索引必须指向当前视图内已认证的在线缓存节点，拦截非法索引、未认证节点注入及 `REMOVAL_QUERY` 伪造驱逐；4）TLV 结构边界：严格校验组件长度 4 字节对齐、禁止重复冲突组件、拒绝长度溢出或尾部截断。

实现仅依赖 C++17 标准库，无第三方依赖，在 macOS 下干净编译无警告，配套自包含测试集覆盖认证降级拦截、`Receive ID` 重放与回绕、非首节点伪造 `REDIRECT_ASSIGN`、非法桶索引越界及畸形 TLV 校验。
