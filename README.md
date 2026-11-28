微服务认证中台在弃用易受算法混淆的 JWT 并迁移至 PASETO v4（Platform-Agnostic Security Tokens Version 4）时，需要一个严格遵循 PASETO v4 与 PASERK v4 规范的令牌签发/验证与密钥标识包，防止因 PAE（Pre-Authentication Encoding）编码错误引发的边界拼接碰撞、未验证的 Footer 注入、缺失隐式断言（Implicit Assertions）绑定导致跨环境重放，以及不规范 Base64URL 填充走私。请在当前仓库中实现一个可导入的 Go 包（零外部依赖，仅使用 Go 标准库 `crypto/ed25519`、`crypto/sha512`、`crypto/hmac`、`crypto/subtle`，并自行实现 RFC 7693 BLAKE2b 与 XChaCha20）：

1. **严格 PAE 预认证编码与无填充 Base64URL 解析**：严格按 PASETO 规范实现 `PAE(pieces)`（64 位小端 `len(pieces)`，随后对每个片段拼接 64 位小端 `len(piece)` + 原始字节，杜绝不同分段方案产生相同签名输入的规范化碰撞）；实现严格无填充（Unpadded）Base64URL 解码器，拒绝任何 `=` 填充符、非法非规范尾部余位（Non-canonical trailing bits）或空白字符；校验令牌分段结构仅允许 3 段或 4 段（含 Footer），并严格限定头部前缀为 `v4.public.` 或 `v4.local.`（拒绝其他版本或目的降级）。
2. **`v4.public`（Ed25519）与 `v4.local`（XChaCha20 + BLAKE2b-256 认证加密）完整实现**：
   - `v4.public`：使用 Ed25519 对 `PAE(["v4.public.", message, footer, implicit_assertion])` 签名与验签，验证载荷+64 字节签名长度边界。
   - `v4.local`：严格按 PASETO v4 规范从 32 字节对称密钥与 32 字节随机 Nonce 经 BLAKE2b 域分离派生加密密钥 `Ek`、24 字节 XChaCha20 Nonce `n2` 与认证密钥 `Ak`，使用 XChaCha20 加密明文，再以 `Ak` 为密钥计算 `BLAKE2b-256(PAE(["v4.local.", nonce, ciphertext, footer, implicit_assertion]))` 作为 32 字节认证标签；解密时必须先恒定时间校验标签再解密，杜绝填充/密文预言机。
3. **PASERK `k4.lid`/`k4.pid` 密钥标识与安全声明校验**：按 PASERK v4 规范使用 BLAKE2b-264 计算 `k4.lid.` 与 `k4.pid.` 密钥 ID，支持在 Footer 中强制绑定 `kid` 与密钥 ID 匹配；对解析后的 JSON 载荷执行 `exp`/`nbf`/`iat`/`iss`/`aud` 声明与 `implicit_assertion`（如租户 ID/TLS 通道绑定）强校验，拒绝 Footer 超长或嵌套 JSON 深度超限的解析 DoS。

交付 Go 包源码与 `go test` 单元测试（含 PASETO v4 官方测试向量核对），覆盖 `v4.public`/`v4.local` 加解密与验签、PAE 跨片段拼接防碰撞、篡改 Footer 或 `implicit_assertion` 触发验签失败、非规范 Base64URL 余位拒绝以及 `kid` 跨密钥绑定失败等攻防用例。
