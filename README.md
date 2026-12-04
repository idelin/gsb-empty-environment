多租户云资源访问控制平面接入租户自定义 Cedar 策略（`permit`/`forbid`）与外部实体图（Entity Store）时，若仅做浅层语法检查，攻击者可利用恶意 AST 与实体关系绕过平台 `forbid` 护栏或诱发求值死循环：在 `parents` 注入环路（`Group::"a" -> Group::"b" -> Group::"a"`）令 `in` 传递闭包栈溢出；用命名空间短名混淆实体类型，或借可控 `context`/属性触发 `forbid` 求值期类型/缺属性错误，使 `forbid` 被静默跳过而放行同级 `permit`（Error-Ignored Forbid Bypass）；亦或引入未绑定自由变量、`like` 通配符回溯炸弹与 64 位整数溢出绕过配额。面向该 Go（1.21+）授权决策宿主构建可导入、无外部依赖的 Cedar 静态审计与抗绕过求值包。

核心检测与防绕过机制：
1. **Cedar 子集解析与 AST 静态审计**：纯 Go 词法与递归下降解析 `permit`/`forbid` 策略头（`principal`/`action`/`resource` 的 `==`/`in`/`is` 与无约束槽位）及 `when`/`unless` 表达式（`&&`/`||`/`!`、比较、64 位整型 `+`/`-`/`*`、`has`/`like`/`in`、`.attr`/`["attr"]`、实体与集合字面量）；遍历 AST 拦截非作用域自由变量（仅许 `principal`/`action`/`resource`/`context`）、超深嵌套、`like` 过量交替 `*` 回溯退化及 `forbid` 中缺 `has` 护卫的脆弱属性访问。
2. **实体图拓扑与 `in` 防环检验**：接收调用方实体集合，核验 UID 语法合法无重复；运行三色 DFS 或 Tarjan 阻断 `parents` 自环、多跳祖先环与超限深度，保障 `in` 传递闭包在有界步数内终止。
3. **强类型求值与 `forbid` 失败闭锁**：实现 `forbid` 优先的强类型求值器，强制命名空间+类型全称比对杜绝混淆，检查 `int64` 算术溢出；实施非对称错误处理：`permit` 遇缺属性或类型错时忽略，而护栏级 `forbid` 因可控输入触发求值异常时须报 `ForbidEvaluationError` 并默认 Fail-Closed Deny 阻断绕过。

导出 `ParsePolicySet`、`ValidateEntities`、`GuardConfig`、`EvaluateWithAudit` 与 `AuditFinding`，配 `go.mod` 与 `testing` 测试，覆盖合法继承、实体环路、类型混淆、`forbid` 异常闭锁、未绑定变量、整数溢出及 `like` 退化用例。
