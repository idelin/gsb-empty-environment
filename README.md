为出向流量零信任 SOCKS5 代理安全引擎实现可导入的 Go SOCKS5 握手状态机与抗 SSRF 校验包（仅使用 Go 标准库、零第三方依赖，供代理连接调度层调用）：
1. 按 RFC 1928 第 3、4 节与 RFC 1929 实现握手与用户名/密码子协商状态机（VER=0x05、NMETHODS、METHODS），当客户端未提供策略允许的认证方式或方法列表为空时返回 0xFF 并终结状态，严格阻断跳过子协商直接发送 CONNECT/UDP ASSOCIATE 请求的认证绕过，并对凭证比较采用恒定时间校验。
2. 解析目标地址字段（ATYP=0x01 IPv4、0x04 IPv6、0x03 域名）并实现防 SSRF 与防 DNS 重绑定门禁：对域名通过可注入的解析接口获取全部候选 IP，统一拦截环回地址、RFC 1918 私网、IPv6 ULA/链路本地、云元数据段（169.254.169.254）以及 IPv4-mapped IPv6（::ffff:0:0/96）伪装内网地址，且返回锁定后的合法目标 IP 以阻断二次解析重绑定。
3. 按 RFC 1928 第 7 节解析 UDP ASSOCIATE 报文头（2B RSV 必须为 0x0000、1B FRAG、ATYP、DST.ADDR、DST.PORT 与 DATA），校验报文来源 IP/端口与控制通道已绑定客户端一致，拒绝非零 RSV、未授权分片（FRAG!=0）及伪造源地址的 UDP 反射转发包。
提供完整的 go test -race 单元测试，覆盖完整认证与 CONNECT/UDP ASSOCIATE 流程、跳步绕过拦截、IPv4-mapped IPv6 与 DNS 重绑定 SSRF 阻断、非法 UDP 源地址与分片拦截及并发会话安全。
