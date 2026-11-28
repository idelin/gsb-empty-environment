递归 DNS 解析器与企业内网 DNS 防火墙在处理上游权威服务器返回的原始 UDP/TCP DNS 响应报文（RFC 1035/6891）时，需要防御攻击者构造压缩指针环路/前向跳指针导致解析死循环、利用伪造事务 ID/问题段不匹配实施响应欺骗、或通过响应中的 Authority/Additional（Glue）记录夹带域外（Out-of-Bailiwick）NS/A/AAAA 记录投毒缓存。请在当前仓库中实现一个可导入的 Go 包（零外部依赖，仅使用 Go 标准库）：

1. **DNS 原始二进制报文与压缩域名（Label Compression）严格解码**：解析 12 字节头部（ID、Flags、QDCOUNT、ANCOUNT、NSCOUNT、ARCOUNT），严格校验 `QR=1`、QDCOUNT 必须精确为 1、总长度与各节区记录边界严格吻合（拒绝截断与尾部未消费走私字节）；实现域名压缩指针（高两位 `0b11`）解码器，强制检查：(a) 指针必须严格指向报文前方偏移（防止前向跳转与自指/互指环路）；(b) 单个域名跳转次数上限与总展开长度 <= 255 字节、单标签长度 <= 63 字节；(c) 拒绝保留标签类型（高两位 `0b01`/`0b10`）；(d) 正确解析 `RDATA` 含压缩域名的记录（`CNAME`/`NS`/`PTR`/`MX`/`SOA`）以及 EDNS0 `OPT`（Type 41）伪记录（校验仅允许在 Additional 段出现至多 1 条且归属根域 `.`）。
2. **响应匹配与 0x20 大小写随机化防伪造验证**：将上游响应与发起的待决查询 `(txID, qname_case_sensitive, qtype, qclass, server_zone)` 严格比对：校验事务 ID、问题段 QTYPE/QCLASS 以及支持 RFC draft-vixie 0x20 大小写位完全一致（不区分大小写匹配但 0x20 大小写位被篡改即判定为猜测伪造响应）；拦截未请求却返回非关联 Answer 的响应。
3. **严格 Bailiwick（RFC 2181/5452）域外缓存投毒过滤与信任级别判定**：对权威服务器（负责区域 `zone`）返回的全部 Answer、Authority、Additional 记录执行严格的 In-Bailiwick 校验：仅接受归属于该 `zone` 或其子域内的记录，且对 Additional 段中的 Glue（A/AAAA）记录进一步校验其域名必须被同一响应 Authority 段中的有效 NS 记录所引用；拦截任何试图覆盖父域、兄弟域或无关域（如查询 `a.evil.com` 却在 Additional 段注入 `bank.com` 的 A/NS 记录）的域外投毒记录，以及多 CNAME 链跳转越界或 CNAME 与其他类型记录同主名并存的 RFC 冲突。

交付 Go 包源码与 `go test` 单元测试，覆盖合法多层压缩响应与 CNAME 链、自指/互指压缩指针环路阻断、超长 255 字节展开拒绝、0x20 大小写篡改拦截、域外 Glue/Authority 缓存投毒过滤及多 OPT 伪记录拒绝等攻防场景。
