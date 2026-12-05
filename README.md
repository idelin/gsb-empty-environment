金融审计日志汇聚网关在接收核心防火墙与堡垒机发来的 RFC 5424 Syslog 流时，攻击者入侵中间转发节点后常删掉关键入侵日志、调换顺序或截断日志尾部。请为 Go 审计汇聚服务实现一个可导入的 RFC 5848（Signed Syslog Messages）验证与签名包，仅依赖 Go 标准库，完整实现 `ssign` 与 `ssign-cert` 结构化数据解析、证书分片重组与日志流防篡改检测。

RFC 5424 与 RFC 5848 线格式解析：严格解析 RFC 5424 Syslog 报文（PRI、VERSION、TIMESTAMP、HOSTNAME、APP-NAME、PROCID、MSGID、STRUCTURED-DATA 与 MSG），提取 RFC 5848 定义的 `[ssign ...]` 签名块元素与 `[ssign-cert ...]` 证书块元素。针对 `ssign`，解析并校验参数 `ver`（前 2 位版本 `"01"`、1 位哈希算法、1 位签名方案）、`rsid`（Reboot Session ID，1–9999999999）、`sg`（Signature Group，0–3）、`spri`（Signature Priority）、`gbc`（Global Block Counter）、`fmn`（First Message Number）、`cnt`（本块覆盖日志条数）、`hb`（空格分隔的 Base64 SHA-256 摘要列表）以及 `sign`（Base64 编码签名）；针对 `ssign-cert`，解析 `tpb`（总载荷字节数）、`idx`（当前片起始偏移）、`fbi`（片段索引）、`key`（DER 公钥或 X.509 证书片段）与自身 `sign` 字段。严格拒绝缺失必填参数、重复同名参数、非法转义或 `cnt` 与 `hb` 摘要个数不匹配的畸形签名块。

证书重组、规范化签名核验与密码学绑定：支持跨多条乱序或分片到达的 `ssign-cert` 重组出发送端签名公钥/证书，校验分片偏移连续无空洞、无冲突覆盖且总长精确等于 `tpb`，并经受信任根验证书链与签名块自身签名；未完成证书锚定前收到的 `ssign` 块不得直接采信，须暂存待验或按策略拒绝。验证 `ssign` 签名时，按 RFC 5848 第 4.2.5 节精确构造规范化签名输入（从 `ver` 起直至 `hb` 末尾的 `ssign` 内容，剔除 `sign="..."` 参数本身），使用 ECDSA P-256（或配置允许的算法）验签，并将 `hb` 中每个摘要与对应序号的原始 RFC 5424 日志整行字节的 SHA-256 逐一比对。

防删除、防截断、防重排与跨重启防重放不变量：按（发送端身份、Signature Group `sg`、Reboot Session ID `rsid`）维护严格状态机。同一 `rsid` 内，`gbc` 必须严格单调递增且相邻签名块的 `[fmn, fmn + cnt - 1]` 区间必须无缝衔接，任何编号空洞（表明被删除日志）、区间重叠、日志顺序与 `hb` 顺序不符，或尾部存在未被签名块覆盖且超时未封口的悬空日志，均须输出精确的缺失序号范围与篡改类型（Deletion / Reordering / Modification / Truncation）。`rsid` 严禁回退到历史已关闭会话，防止攻击者重放设备旧重启周期的合法签名日志流；当 `sg` 配置策略与实际日志 PRI 映射不符时，拒绝跨组混签绕过。

在包内编写全面的 `go test` 单元测试，涵盖 `ssign-cert` 多片重组与冲突覆盖拒绝、完整日志流签验闭环、单条日志正文篡改、中间删行、相邻两行调换顺序、尾部截断以及旧 `rsid` 整段重放拦截。
