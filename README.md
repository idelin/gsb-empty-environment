开放银行与跨域 API 网关在转发敏感请求时，通过 RFC 9421 HTTP Message Signatures 对请求头与派生目标字段执行端到端身份认证。请为 Go 网关宿主实现可导入的签名核验与防重放组件，仅依赖 Go 标准库，由调用方提供密钥目录查询与验签回调。

协议与格式约束：解析 RFC 8941 Structured Fields 字典形式的 `Signature-Input` 与 `Signature` 头，支持同一消息携带多个命名标签（如 `sig1`、`sig2`）并按策略选择必需标签。覆盖组件列表（Covered Components）须支持普通 HTTP 字段（小写化、多值以逗号加单空格合并、去除首尾空白）及派生组件 `@method`、`@authority`、`@scheme`、`@target-uri`、`@request-target`、`@path`、`@query`、`@query-param`（带 `name` 参数）与 `@status`。签名基串（Signature Base）须严格按覆盖列表顺序逐行拼接，末尾附加 `@signature-params` 行且无尾随换行。

攻击模型与拦截不变量：攻击者可能在同一签名覆盖列表中重复声明同一组件以制造解析器歧义，或在 `alg` 参数中指定弱算法与 `keyid` 绑定的密钥类型不匹配（算法混淆攻击），或篡改未受覆盖的关键头部与查询参数，或截获合法请求在有效期内重放。组件必须强制校验：`Signature-Input` 中声明的 `keyid` 与 `alg` 须与调用方密钥目录严格匹配，拒绝未知或降级算法；覆盖列表中不得出现重复组件标识（含参数完全一致的重复项），且必须满足策略要求的最小覆盖集合；校验 `created` 与 `expires` 时间窗（防时钟超前与过期），并以 `(keyid, nonce, tag)` 或签名指纹维护有界防重放窗口，拒绝同窗口内二次提交。

关键边界与测试要求：处理带转义字符的 Structured Field 字符串、缺失或空查询参数、大小写混合头名及多值头折叠；通过单元测试覆盖合法多标签验签、重复组件拒绝、算法混淆阻断、篡改 `@query-param` 失效、过期与重放拦截等场景，所有测试不依赖外部网络或第三方库。
