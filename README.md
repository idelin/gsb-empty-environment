物联网边缘资源服务器（RS）依据 ACE-OAuth 框架（RFC 9200）及其 OSCORE 配置文件（RFC 9203）验证受限客户端提交的持有证明（PoP）访问令牌，并建立双向受保护的安全上下文。为 Go 边缘网关实现可导入的令牌核验与安全上下文协商组件，仅用标准库，CBOR/COSE 底层验签或解密接口可由调用方注入。

数据结构与交互流程：资源服务器接收经授权服务器（AS）保护的 CWT（CBOR Web Token）访问令牌，解析核心声明 `iss`、`sub`、`aud`、`exp`、`nbf`、`cti`、`scope` 及 `cnf` 中的 `OSCORE_Input_Material`（包含整数键映射的 `id`、`ms` 主密钥、`version`、`hkdf`、`alg`、`salt`、`contextId`）。随后通过 `/authz-info` 交换客户端随机数 `N1` 与服务端随机数 `N2` 及各自分配的 Recipient ID，按 RFC 9203 规则将 `Master Salt` 组合 `N1 || N2` 派生新的 OSCORE Sender/Recipient Key 与 Common IV，并绑定对应的访问权限范围。

攻击模型与安全不变量：攻击者可能重放已过期的 CWT 或在其他 RS 上签发的令牌（跨受众混淆），或重用相同 `N1` 与 `Recipient ID` 制造 Nonce 重用与密钥流碰撞，或提交缺少 `ms`/`id` 的畸形 `OSCORE_Input_Material` 导致默认弱算法回退，或以旧 Partial IV 重放受保护请求。组件必须保证：严格验证 `aud`、`exp`/`nbf` 时效与 `cti` 防重放；拒绝同一安全上下文内 Sender ID 与 Recipient ID 冲突或跨客户端 ID 碰撞；强制校验 `N1`/`N2` 非空且达到最小字节长度，派生上下文与令牌 `scope` 及到期时间强绑定，令牌过期或被撤销时立即吊销上下文；内置基于滑动位图窗口的 Partial IV 抗重放机制，拒绝窗口外或已消费的序号。

测试与验收要求：编写覆盖完整 CWT 核验与 `N1`/`N2` 上下文派生、跨 `aud` 令牌拦截、过期令牌拒绝、重复 `Recipient ID` 碰撞防护、`scope` 越权阻断以及滑动窗口防重放与回绕边界的单元测试。
