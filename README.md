企业 VoIP 信令网关（SIP Registrar/Proxy）在升级至 RFC 8760 增强型摘要认证时，需要防御中间人将 `SHA-256` 挑战降级为弱算法 `MD5`、利用重复 `nc`（nonce-count）重放 `INVITE`/`REGISTER` 请求，以及借伪造 `userhash` 绕过账号锁定策略。请为该 C++17 信令宿主实现可嵌入的 SIP Digest 认证引擎。

协议与字段规范：组件生成 `WWW-Authenticate` / `Proxy-Authenticate` 挑战并校验客户端提交的 `Authorization` / `Proxy-Authorization` 凭据。核心参数包括 `username`、`realm`、`nonce`、`uri`、`response`、`algorithm`（支持 `SHA-256` 与 `SHA-256-sess`）、`cnonce`、`opaque`、`qop`（`auth` 或 `auth-int`）、8 位十六进制 `nc` 以及 `userhash` 布尔标志。内置标准 SHA-256 计算 `H(A1)`、`H(A2)` 与最终 `response`，当 `qop=auth-int` 时 `A2` 必须包含请求体摘要 `H(entity-body)`；当 `userhash=true` 时，根据 `H(username:realm)` 校验隐私化用户名映射并防止与未哈希同名用户混淆。

安全不变量与防御边界：1）防算法与保护级别降级：服务策略禁止 `MD5` 或无 `qop` 的旧模式时，任何缺少 `qop`、降级为 `MD5` 或试图在策略要求 `auth-int` 时仅提交 `auth` 的凭据均须直接拒绝；2）`nonce` 生命周期与 `nc` 抗重放：每个签发出的 `nonce` 绑定 `realm`、签发时刻、单调过期上限、最大使用次数与 `opaque` 校验值；同一 `nonce` 下维护严格递增或有限窗口去重的 `nc` 追踪器，拒绝重复 `nc`、零值 `nc`、非法非 8 位十六进制格式以及跨 `realm`/`opaque` 混用；3）请求上下文绑定：校验凭据中的 `uri` 与实际 SIP Request-URI 的规范化一致性，以及请求方法（如 `INVITE` vs `BYE`）参与 `A2` 计算，防止合法 `REGISTER` 凭据被重放用于 `INVITE`；4）`stale=true` 语义隔离：仅当密码学 `response` 正确但 `nonce` 已过期时才返回 `stale=true` 提示无感续签，凭据本身错误绝不置位 `stale`，防止攻击者借 `stale` 状态探测密码正确性；5）响应摘要比较全程使用常量时间。

工程基于纯 C++17 标准库，无第三方依赖，在 macOS 下零告警编译，配套自包含单元测试覆盖 `SHA-256`/`SHA-256-sess`、`auth-int` 正文篡改检测、`userhash` 映射、`nc` 重放拦截、算法降级与 `stale` 侧信道防护。
