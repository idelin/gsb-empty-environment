分布式对象存储与微服务能力网关采用 Macaroon 分层衰减凭证，支持离线追加第一方限制条件（First-party Caveat）或委托外部服务签发第三方放电票据（Discharge Macaroon）。对抗场景中，攻击者常截断末尾 Caveat 恢复高权限、把针对其他主凭证的合法放电票据移植到当前请求、构造互相引用的第三方 Caveat 环路拖垮或绕过核验，或塞入未知谓词企图默认放行。为该能力网关宿主编写仅基于 Go 标准库的可导入 `macaroon` 核验包，第三方 `vid` 对称解封由调用方回调提供。

核心编码与安全不变量：
1. **严格二进制 v2 帧解析**：按 Macaroon Binary v2 解码（`Location=1`、`Identifier=2`、`EOS=0`、`VID=4`、`Signature=6` 及 Varint 长度），校验段顺序，拒绝非最短 Varint、越界长度、超限 Caveat 数、非 32 字节签名与尾随脏字节。
2. **分层 HMAC-SHA256 链防截断**：以根密钥与 `identifier` 计算 `sig_0 = HMAC-SHA256(root_key, identifier)`；第一方按 `sig_k = HMAC(sig_{k-1}, cid)`、第三方按 `sig_k = HMAC(sig_{k-1}, HMAC(sig_{k-1}, vid) || HMAC(sig_{k-1}, cid))` 推进，末态经 `crypto/subtle.ConstantTimeCompare` 校验。
3. **第三方放电绑定与环路阻断**：用当前 `sig_{k-1}` 解封 `vid` 得子根密钥 `c_key`，匹配 `cid` 放电票据并核验其通过 `HMAC(zero_32B, primary_sig || raw_discharge_sig)` 绑定至主凭证末签，拦截跨主凭证移植；递归核验嵌套放电票据时维护访问路径与深度/节点预算，检出环路立即报 `DischargeCycleDetected`，拒收孤立放电票据。
4. **谓词单调收紧与失败闭合**：内置求值器支持 `time < RFC3339`、`op in {read,write,delete}`、`path prefix /a/b/`、`ip in CIDR` 与 `max_bytes <= N`；主凭证与全部放电票据的第一方谓词逻辑合取同时满足，未知谓词一律失败闭合。

模块包含 `go.mod` 与完整 `testing` 套件，覆盖离线衰减、嵌套放电绑定、截断/重排 Caveat、跨主凭证移植、环路检测、孤立放电与未知谓词失败闭合。
