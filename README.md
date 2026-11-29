为递归域名解析安全校验组件实现可导入的 Go DNSSEC 信任链与否定存在证明校验包（仅使用 Go 标准库、零第三方依赖，供递归解析器响应验证管线调用）：
1. 按 RFC 4034 解析 DNSKEY、DS 与 RRSIG 线格式记录，按附录 B 计算 Key Tag，按第 6.2 节对域名标签执行规范小写化与规范 RRset 排序后，使用标准库 ECDSA P-256/SHA-256 与 RSA-SHA256 完成从信任锚 DS 到子域 DNSKEY 再到目标 RRSIG 的完整签名链校验，并按 RFC 1982 序列号算术核对 Signature Inception 与 Expiration 时间窗口。
2. 按 RFC 5155 实现 NSEC3 否定存在证明验证：计算迭代 SHA-1 哈希并参照 RFC 9276 强制限制最大迭代次数上限以阻断哈希计算耗尽攻击，完整核验 Closest Encloser、Next Closer Name 与 Wildcard 的 Base32Hex 环形区间覆盖关系，拒绝缺失任一覆盖区间的伪造 NXDOMAIN 或 NODATA 响应。
3. 实现算法降级与 Opt-Out 滥用防御：当父域 DS 集合包含高强度算法时阻断剥离强签名回退至弱算法或无签名状态的降级响应，并拦截 NSEC3 链未闭合或非法利用 Opt-Out 掩盖已签名子域的欺骗报文。
提供完整的 go test -race 单元测试，覆盖完整 DS-DNSKEY-RRSIG 信任链验签、过期与未来 RRSIG 拒收、NSEC3 环形区间回绕覆盖、超限迭代次数拦截、算法剥离降级防御及并发校验安全。
