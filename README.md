企业无线接入控制器在无证书环境下采用 EAP-PWD（RFC 5931）为终端执行基于口令的双向认证。为 C++17 认证守护进程编写可嵌入的协议状态机库，仅使用语言标准库，由调用方注入素数域椭圆曲线群运算与哈希原语，负责 EAP-PWD-ID、EAP-PWD-Commit 与 EAP-PWD-Confirm 三阶段报文的帧重组、状态迁移与会话密钥派生。

协议格式按 RFC 5931 大端二进制编码：EAP-PWD 头部包含 L（长度标志）、M（分片续传标志）与 6 位 EAP-PWD-Exch 字段（1=ID、2=Commit、3=Confirm），L 置位时紧随 4 字节总长 Total-Length。ID 交换携带 Group-Descr（2 字节）、Random-Function、PRF、Token（4 字节）与 Prep 标识及 Peer/Server 身份字符串；Commit 交换包含标量 Scalar 与曲线点 Element；Confirm 交换承载确认摘要。

攻击模型与安全不变量：中间人或恶意终端可能伪造不在主素数阶子群内的非法曲线点、无穷远点或零标量以触发小子群泄漏，或将对端发出的 Scalar/Element 原样反射回传以绕过口令验证，或通过超长分片与乱序 Exch 编号破坏状态机。库必须严格校验：Scalar 须落在 [1, q-1] 区间；Element 须满足曲线方程且非无穷远点、位于素数阶子群；Peer 与 Server 的 Scalar、Element 均不得相等（阻断反射攻击）；Token 须与 ID 阶段严格绑定；仅在 Confirm-Peer 与 Confirm-Server 摘要均经恒定时间比对通过后，才允许导出 MK、EMSK 与 Session-ID，并在任意阶段失败时立即归零临时状态且拒绝回退到旧阶段。

边界与验证要求：覆盖分片重组（首片带 L、中片无 L、末片 M=0）、总长不匹配、重复分片与分片超限；验证非法曲线点、越界标量、反射 Commit、伪造 Confirm 摘要与跳过 ID 阶段直接发送 Commit 均被准确拒绝并返回结构化错误码，同时以正常三阶段交互验证 MK/EMSK 派生一致性。随源码提供构建配置与自包含单元测试套件。
