跨机构联合身份认证平台在接入 OpenID Federation 1.0 实体（RP/OP/Intermediate/Trust Anchor）时，需要对离线/拉取到的 Entity Configuration 与 Subordinate Statement 集合执行信任链解析、密码学密钥绑定验证以及 `metadata_policy` 策略合并，防止恶意中间机构私自放宽 Trust Anchor 的安全基线（例如允许弱签名算法或开放通配重定向 URI）、制造实体环路或使用过期的下级声明伪造信任。请在当前仓库中实现一个可导入的 Go 包（零外部依赖，仅使用 Go 标准库）：

1. **Entity Statement（JWT）解析与信任链拓扑构建**：验证每个 Entity Configuration（自签名，`iss == sub`，`typ == "entity-statement+jwt"`）和 Subordinate Statement（上级签发，`iss != sub`，`sub` 为下级实体标识，且包含下级的 `jwks`）；从目标叶实体出发沿 `authority_hints` 向上追踪至配置的 Trust Anchor，严格检测环路、最大路径长度限制（`constraints.max_path_length`）、命名空间约束（`constraints.naming_constraints` 的 `permitted`/`excluded` 域名后缀匹配）及每级声明的 `iat`/`exp` 有效期；严格校验证书链密码学绑定：叶实体与每级中间实体的自签名必须使用其上级 Subordinate Statement 中公布的 `jwks` 公钥验证，且 Trust Anchor 使用本地预置公钥验证，拒绝任意自声明密钥未获上级背书的伪造链。
2. **OpenID Federation 1.0 `metadata_policy` 严格合并算法**：按规范自顶向下（Trust Anchor → Intermediate → Leaf）合并各级 `metadata_policy` 操作符：`value`、`add`、`default`、`one_of`、`subset_of`、`superset_of`、`essential`；严格执行规范冲突判定规则（例如下级 `value` 与上级 `value` 不等、`subset_of` 与 `superset_of` 产生空集、下级试图把上级的 `essential: true` 改为 `false`、下级 `one_of` 引入上级未允许的选项等均必须报错拒绝策略降级）。
3. **合并策略应用于叶实体 Metadata 及安全合规判定**：将最终合并策略应用于叶实体的 `metadata`（如 `openid_relying_party` 的 `grant_types`、`id_token_signed_response_alg`、`redirect_uris`），自动补齐 `default`/`add`、校验 `essential`/`one_of`/`subset_of`/`superset_of` 约束并拦截违反最终策略的叶实体配置。

交付 Go 包源码与 `go test` 单元测试（测试中动态生成 ECDSA/RSA 密钥并签发完整 JWT 链），覆盖多层合法信任链与策略合并、中间机构试图放宽 `one_of` 算法策略触发冲突拦截、下级密钥与上级声明 `jwks` 不匹配、`max_path_length` 超限、`naming_constraints` 域名违例及实体环路阻断等场景。

## 实现与使用

包名为 `federation`，仅依赖 Go 标准库。核心入口：

- `ParseEntityStatement` / `VerifyEntityStatement`：解析并校验证书结构或签名。
- `NewResolver` / `ResolveTrustChain`：从离线 JWT 集合解析到本地 Trust Anchor 的完整信任链。
- `MergeMetadataPolicies`：按 Trust Anchor → Intermediate → Leaf 顺序严格合并策略。
- `ApplyMetadataPolicy`：将最终策略应用到叶实体 metadata，并补齐 `default`/`add`。

```go
import federation "formal.local/w29-0b61fd743c"

anchors := federation.TrustAnchorSet{
    "https://ta.example.com": trustAnchorJWKS,
}
chain, err := federation.ResolveTrustChain(
    "https://rp.example.com/client",
    offlineJWTs,
    anchors,
    federation.WithNow(time.Now()),
)
if err != nil {
    return err
}
rpMetadata, err := chain.MetadataFor("openid_relying_party")
```

解析器只使用 Trust Anchor 的本地预置密钥验证 Trust Anchor，以及使用每级 Subordinate Statement 发布的 `jwks` 验证其下级 EC；子实体 EC 自声明的额外公钥也必须被上级声明覆盖。策略合并拒绝 `one_of` 扩张、`essential` 降级、冲突的 `value`/`default`，以及产生空可行集的 `subset_of`/`superset_of` 组合。

运行验证：

```sh
go test ./...
go vet ./...
```
