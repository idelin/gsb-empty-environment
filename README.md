VoIP 会话边界控制器（SBC）在处理不可信 SIP（RFC 3261）与 SDP（RFC 4566）原始信令流时，需要拦截攻击者利用重复 `Content-Length` 实施流式信令走私、利用 `Max-Forwards` 缺失与 `Via`/`Route` 伪造制造信令环路放大、利用 `SDP c=`/`m=` 注入劫持媒体流至恶意地址（RTP Bleed / Media Hijacking），以及重放 HTTP Digest 认证凭据。请在当前仓库中实现一个可导入的 Go 包（零外部依赖，仅使用 Go 标准库）：

1. **SIP 原始报文严格解析与流式走私阻断**：按 CRLF 严格解析请求行/状态行（校验 `SIP/2.0` 与合法 Method/StatusCode）、全部消息头（统一识别规范名与紧凑缩写形式，如 `l`/`Content-Length`、`v`/`Via`、`f`/`From`、`t`/`To`、`i`/`Call-ID`、`m`/`Contact`）及消息体；强制拦截：(a) 多个冲突或重复的 `Content-Length`（含同时出现 `Content-Length` 与紧凑头 `l`）、负值/非数字/前导零长度或实际体长不符（TCP 流场景下精确按声明长度切分并校验下一报文起点）；(b) 头部名含空格或裸 `
` 折行走私；(c) 缺失必需头（`Via`、`From`、`To`、`Call-ID`、`CSeq`、`Max-Forwards`）或 `CSeq` 方法名与请求行不一致。
2. **防信令环路与路由劫持核验**：校验 `Max-Forwards` 范围（`0 <= mf <= 70`，收到 0 时按规范仅允许本地终结不可转发）；解析全部 `Via` 头的 `branch` 参数（必须以魔数 `z9hG4bK` 开头）与源地址，检测本机地址/同 `branch` 重复出现构成的路由环路，以及 `Route`/`Record-Route` 中指向内网私有/环回地址的 SSRF 路由注入。
3. **RFC 7616/2617 Digest 认证防重放与 SDP 媒体地址边界审计**：实现服务端 `Authorization` / `Proxy-Authorization`（支持 SHA-256 与 MD5 校验、`qop=auth` 强制要求拒绝无 qop 降级），校验 `nonce` 由本机签发且未过期、`uri` 与 Request-URI 一致，并为每个 `nonce` 维护严格递增的 32 位十六进制 `nc`（nonce-count）防重放状态机；当 `Content-Type` 为 `application/sdp` 时解析 SDP 行（`v=0`、`o=`、`s=`、`c=`、`t=`、`m=`），拦截重复冲突的 `c=` 覆盖、非法端口（0 以外越界）、以及将媒体目标指向受保护内网/环回/多播地址的 RTP 劫持。

交付 Go 包源码与 `go test` 单元测试，覆盖合法 INVITE+SDP 与 Digest SHA-256 认证、`Content-Length`+`l` 双头走私拦截、`Via` 环路与 `Max-Forwards=0` 阻断、Digest `nc` 回退/重放拒绝与无 `qop` 降级拦截以及 SDP 指向内网地址劫持检测等场景。
