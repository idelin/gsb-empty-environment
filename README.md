物联网边缘资源服务器（RS）依据 ACE-OAuth 框架（RFC 9200）及其 OSCORE 配置文件（RFC 9203）验证受限客户端提交的持有证明（PoP）访问令牌，并建立双向受保护的安全上下文。为 Go 边缘网关实现可导入的令牌核验与安全上下文协商组件，仅用标准库，CBOR/COSE 底层验签或解密接口可由调用方注入。

数据结构与交互流程：资源服务器接收经授权服务器（AS）保护的 CWT（CBOR Web Token）访问令牌，解析核心声明 `iss`、`sub`、`aud`、`exp`、`nbf`、`cti`、`scope` 及 `cnf` 中的 `OSCORE_Input_Material`（包含整数键映射的 `id`、`ms` 主密钥、`version`、`hkdf`、`alg`、`salt`、`contextId`）。随后通过 `/authz-info` 交换客户端随机数 `N1` 与服务端随机数 `N2` 及各自分配的 Recipient ID，按 RFC 9203 规则将 `Master Salt` 组合 `N1 || N2` 派生新的 OSCORE Sender/Recipient Key 与 Common IV，并绑定对应的访问权限范围。

攻击模型与安全不变量：攻击者可能重放已过期的 CWT 或在其他 RS 上签发的令牌（跨受众混淆），或重用相同 `N1` 与 `Recipient ID` 制造 Nonce 重用与密钥流碰撞，或提交缺少 `ms`/`id` 的畸形 `OSCORE_Input_Material` 导致默认弱算法回退，或以旧 Partial IV 重放受保护请求。组件必须保证：严格验证 `aud`、`exp`/`nbf` 时效与 `cti` 防重放；拒绝同一安全上下文内 Sender ID 与 Recipient ID 冲突或跨客户端 ID 碰撞；强制校验 `N1`/`N2` 非空且达到最小字节长度，派生上下文与令牌 `scope` 及到期时间强绑定，令牌过期或被撤销时立即吊销上下文；内置基于滑动位图窗口的 Partial IV 抗重放机制，拒绝窗口外或已消费的序号。

测试与验收要求：编写覆盖完整 CWT 核验与 `N1`/`N2` 上下文派生、跨 `aud` 令牌拦截、过期令牌拒绝、重复 `Recipient ID` 碰撞防护、`scope` 越权阻断以及滑动窗口防重放与回绕边界的单元测试。

---

## 实现说明（`package aceoscore`）

本目录即一个仅依赖 Go 标准库的可导入模块（`go 1.22`，无第三方依赖），实现上述 RS 侧令牌核验与 OSCORE 安全上下文协商组件。

**文件布局**
- `cbor.go`：手写确定性 CBOR 编解码器（RFC 8949，支持整数/字节串/文本/数组/Map/Tag/简单值/浮点）。
- `cwt.go`：CWT 声明解析（`iss=1`、`sub=2`、`aud=3`、`exp=4`、`nbf=5`、`iat=6`、`cti=7`、`cnf=8`、`scope=9`）、严格时效/受众/签发方校验、`CTIStore` 防重放缓存。
- `material.go`：`cnf[4]`（`osc`）中的 `OSCORE_Input_Material` 解析（RFC 9203 标签 `id=0/version=1/ms=2/hkdf=3/alg=4/salt=5/contextId=6`，兼容文本键与早期草案 1-based 编号）、COSE 算法表与强制 allow-list 校验（缺失/未知算法直接拒绝，不做弱默认回退）。
- `algorithms.go` / `kdf.go`：RFC 5869 HKDF（含 RFC 5869 测试向量校验）与 RFC 8613 §3.2.1 的扁平 `info = [id, id_context, alg_aead, type, L]` 派生；`Master Salt = salt || N1 || N2`（RFC 9203 §4.3）；AEAD nonce 与 Partial IV 编解码。
- `replay.go`：基于滑动位图的 Partial IV 抗重放窗口（任意宽度、跨 uint64 字移位、窗口外/已消费拒绝、并发安全）。
- `context.go`：`SecurityContext`（scope/exp 强绑定、吊销/过期、`ObserveRequest`）与 `Registry`（ID1=RS Sender ID、ID2=RS Recipient ID 的跨上下文碰撞检测、CTI 索引、过期清扫、吊销）。
- `exchange.go`：`/authz-info` 的 `application/ace+cbor` 信封（请求标签 `access_token=1/nonce1=40/ace_client_recipientid=43`；响应 `nonce2=42/ace_server_recipientid=44`）与 `Gateway` 门面（校验→注入式 COSE 验签→派生→注册→请求守卫/吊销）。
- `options.go` / `cose.go`：`CWTProtector` 注入接缝（COSE 验签/解密由调用方实现）、`crypto/rand` 与确定性生成器，以及一个标准库 HMAC-COSE_Sign1 参考保护器/签名器。
- `*_test.go`：约 70 个测试，覆盖任务列出的全部验收点。

**快速使用**

```go
gw, err := aceoscore.NewGateway(aceoscore.GatewayConfig{
    Audience:  "rs-edge.example",      // 本 RS 标识，aud 必须命中
    Issuer:    "https://as.example",  // 可选：强制 iss
    Protector: myCOSEVerifier,        // 实现 aceoscore.CWTProtector（COSE 验签/解密）
    // CTIStore/Registry/Generator/Clock/WindowSize 均可注入；缺省为内存实现
})

// payload 为 POST /authz-info 的 application/ace+cbor 请求体
respCBOR, ctx, err := gw.HandleAuthzInfoPayload(payload)
// respCBOR 返回给客户端：{42: N2, 44: ID2}
_ = respCBOR

// 后续 OSCORE 请求：kid 携带客户端 Sender ID（即协商出的 ID2），
// piv 为 OSCORE 选项中的 Partial IV，scope 为该请求所需权限。
if err := gw.GuardRequest(kid, partialIV, "temperature_h"); err != nil {
    // ErrAudienceMismatch/ErrTokenExpired/ErrCTIReplay/ErrScopeDenied/
    // ErrReplay/ErrOutsideWindow/ErrRecipientIDCollision/... 用 errors.Is 分类
}

gw.RevokeToken(cti)        // 令牌撤销 -> 立即吊销上下文并移除索引
gw.SweepExpiredContexts()  // 清扫超过 exp 的上下文
```

RS 侧 ID 角色映射（RFC 9203 + RFC 8613）：客户端生成的 `ID1`（标签 43）作为 RS 的 Sender ID（派生 RS Sender Key，用于响应加密）；RS 生成的 `ID2`（标签 44）作为 RS 的 Recipient ID（派生 RS Recipient Key，用于解密客户端请求；客户端请求 OSCORE `kid` 即 ID2）。

**测试**

```bash
go test -count=1 ./...          # 全部单元/验收测试
go test -race -count=1 ./...    # 含并发窗口的竞态检测
go vet ./... && gofmt -l .      # 静态检查与格式
```

验收场景与测试对应：完整 CWT+N1/N2 派生见 `TestAcceptance_FullCWTAndN1N2Derivation`；跨 `aud` 拦截见 `TestAcceptance_CrossAudienceTokenIntercepted`；过期/`nbf` 见 `TestAcceptance_ExpiredAndNotBeforeTokensRejected` 与 `cwt_test.go`；重复 Recipient ID/ID1/ID2 碰撞与重试见 `TestAcceptance_DuplicateRecipientIDCollisionProtection`；`scope` 越权见 `TestAcceptance_ScopePrivilegeEnforcement`；滑动窗口、字边界与回绕见 `replay_test.go` 与 `TestAcceptance_SlidingWindowReplayAndBoundary`、`TestAcceptance_WindowWordWrapBoundary`；撤销/过期即时失效见 `TestAcceptance_ExpiryAndRevocationInvalidateContext`；CTI 重放见 `TestCTIStoreRejectsReplay`、`TestAcceptance_CTIReplayAcrossSubmissions`。
