现代高安全 Web 应用拟引入 SQRL（Secure Quick Reliable Login）无密码公钥登录，服务端既要防范挑战重放与跨站参数篡改，也要安全处理用户的密钥轮换、账户临时禁用与解锁恢复。请用纯 Go 标准库（crypto/ed25519、crypto/hmac 等）为身份认证网关编写可导入的 SQRL 服务端认证与账户状态机包。包需生成带防枚举 MAC、有效期及可选请求源 IP 绑定的高熵一次性挑战 nut，解析客户端表单中的 Base64url 编码 client 载荷（ver、cmd 支持 query/ident/disable/enable/remove、opt 支持 suk/cps/sqrlonly/hardlock、idk、pidk、suk、vuk）、server 回显串以及 ids、pids、urs 三类 Ed25519 签名。校验逻辑须以 idk 对原始 client+server 字节严格验签，当用户发起身份换钥（携带 pidk）时同步验证 pids 签名并核对历史身份归属，执行 enable 或 remove 等敏感解锁操作时必须强制验证 urs 签名与账户已登记的 vuk 匹配；精准维护并编码 TIF（Transaction Information Flags）位图（含 ID match 0x01、Previous ID match 0x02、IP matched 0x04、SQRL disabled 0x08、Command failed 0x40、Client failure 0x80）。引擎须确保每个 nut 严格一次性原子消费并签发下一跳 nut，阻断 nut 重放、篡改 server 串、缺少有效 urs 强行解禁以及伪造 pidk 劫持原账号。配套 Go 单元测试覆盖完整登录、换钥迁移、禁用解锁与各类重放及越权攻击。

---

## 交付实现：`sqrl` 包

本仓库在 `sqrl/` 目录提供纯标准库实现的可导入包 `formal.local/w07-78243a4f05/sqrl`（仅依赖 `crypto/ed25519`、`crypto/hmac`、`crypto/rand`、`crypto/sha256` 等标准库）。

**模块组成**
- `sqrl/tif.go`：TIF 位图常量（`TIFIDMatch=0x01`、`TIFPreviousIDMatch=0x02`、`TIFIPMatched=0x04`、`TIFSQRLDisabled=0x08`、`TIFCommandFailed=0x40`、`TIFClientFailure=0x80`）、组合与 `%04X` 编解码。
- `sqrl/payload.go`：Sqrl64（RawURL Base64，兼容带填充）解码；client 事务（CRLF/LF 或 `&` 分隔）解析 `ver/cmd/opt/idk/pidk/suk/vuk`；server 回显事务解析/编码；`SigningBytes(client, server)` 返回签名覆盖的**原始表单值拼接字节**；签名/公钥长度校验。
- `sqrl/nut.go`：256-bit `crypto/rand` nonce；nut 令牌二进制结构 `ver|nonce|expUnixNano|ipLen|ip|HMAC-SHA256(secret,前缀)`，常量时间验 MAC；默认 5 分钟有效期；可选源 IP 绑定；互斥锁下 check-and-set 的原子一次性消费；过期清理。
- `sqrl/account.go`：账户状态机 `active → disabled → active`（enable，URS 授权）与 `active/disabled → removed`（remove，URS 授权，保留墓碑防止重新注册）；当前 IDK 索引与历史键索引；换钥迁移保留历史身份。
- `sqrl/engine.go`：`Engine.Process(Request)` 编排：解析 → 原子消费 nut → `idk` 对原始 client+server 验 `ids` → 携带 `pidk` 时验 `pids` 并核对账户当前/历史归属 → 按 cmd 执行状态机（enable/remove 强制用**账户登记的 VUK** 验 `urs`）→ 合成 TIF 并签发下一跳 nut；拒绝返回 `*RejectError`（包装哨兵错误，携带 TIF）。
- `sqrl/http.go`：`HTTPGateway`（`net/http.Handler`）解析 `client/server/ids/pids/urs` 表单与源 IP（可选信任 `X-Forwarded-For`），响应 `server`（含下一跳 nut 与 TIF）与 `tif`；`Engine.MintHandler` / `HTTPGateway.MintHandler` 签发挑战。

**网关接入示例**

```go
engine := sqrl.NewEngine(sqrl.WithSecret(serverSecret), sqrl.WithNutTTL(5*time.Minute))
engine.ProvisionAccount(idkPublicKey, registeredVUK) // 注册/开户时登记身份键与解锁键
gateway := sqrl.NewHTTPGateway(engine)
mux.Handle("/sqrl", gateway)
mux.HandleFunc("/sqrl/mint", gateway.MintHandler())
```

客户端签名约定（与真实 SQRL 一致）：`ids/pids/urs` 均为 Ed25519 对**表单中原始 `client` 值与 `server` 值直接拼接字节**的签名，再做 Sqrl64 编码。

**测试与验证**

```bash
go build ./...
go vet ./...
go test ./... -count=1 -race
```

`sqrl/*_test.go` 含 31 个顶层测试（含子测试），覆盖：完整 ident 登录与下一跳链、32 并发同一 nut 仅一次消费、顺序重放、server/client 字节篡改与换票、IP 绑定不符与无绑定、nut 过期、禁用后登录被拒（TIF `0x4D`）、无/错/伪造 VUK 的 enable 攻击与合法 URS 解锁、remove 的 URS 强制与墓碑、pidk 换钥迁移（TIF `0x06`）与新键后续登录、五类伪造 pidk 劫持/跨账户键冲突、URS 跨事务重放、畸形载荷、跨引擎 MAC 隔离、HTTP 表单端到端与 XFF，以及 `package sqrl_test` 的公开 API 导入测试。
