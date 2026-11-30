# sqlguard

`sqlguard` 是一个可导入 Go 数据库代理/WAF 宿主的 SQL 词法规范化与结构化注入检测包。仅使用标准库，不依赖外部 SQL 解析器。

模块路径：

```go
import sqlguard "formal.local/w27-7004008f12"
```

## 能力

- PostgreSQL/MySQL/SQLite 严格状态机词法分析，返回标识符、关键字、字符串、数字、占位符、注释、操作符和标点。
- PostgreSQL `E'...'` 逃逸串、任意标签 `$tag$...$tag$`、嵌套 `/* /* ... */ */` 注释、`$1` 占位符。
- MySQL `/*!50000 ... */` 版本条件注释按目标版本展开或保持惰性注释；`NO_BACKSLASH_ESCAPES` 模式切换反斜杠语义；`-- `、`#` 注释和反引号标识符。
- SQLite 单引号字符串、双引号/反引号/方括号标识符及 `?`、`?NNN`、`:name`、`@name`、`$name` 参数。
- 模板 AST 骨架逐 token 同构校验。模板占位符只能被一个字符串、数字、`NULL`/`TRUE`/`FALSE` 字面量，或一个带符号数字替换。
- 非空附加语句单独报告 `stacked_statement`；所有词法/语法错误默认 fail closed。
- 未声明方言时同时按 PostgreSQL 与 MySQL 解释，token 语义或可解析性不同即报告 `dialect_ambiguity`。

## 模板校验

```go
guard, err := sqlguard.NewGuard(sqlguard.Config{
    Dialect:      sqlguard.DialectPostgreSQL,
    MySQLVersion: sqlguard.DefaultMySQLVersion, // 仅 MySQL 使用
})
if err != nil {
    panic(err)
}

if err := guard.Register(
    "user-by-id",
    "SELECT id, name FROM users WHERE tenant_id = $1 AND id = $2",
); err != nil {
    panic(err)
}

decision := guard.Check(
    "user-by-id",
    "SELECT id, name FROM users WHERE tenant_id = 7 AND id = 42",
)
if !decision.Allowed {
    // 拒绝请求；decision.Findings 可写入审计日志。
}
```

也可以不创建注册表，直接比较：

```go
decision, err := sqlguard.Compare(
    "SELECT id FROM users WHERE id = $1",
    "SELECT id FROM users WHERE id = 42",
    sqlguard.Config{Dialect: sqlguard.DialectPostgreSQL},
)
```

固定字符串值不能被修改，只有占位符位置是结构洞。例如模板
`WHERE token = $tag$fixed$tag$` 遇到
`WHERE token = $tag$fixed$tag$ OR 1=1 --` 会因多出 token 被拒绝。

MySQL 默认模式中，`'a\' OR 1=1 -- '` 是一个字符串字面量，可作为参数值；
若目标连接启用了 `NO_BACKSLASH_ESCAPES`，同一个输入会提前闭合字符串并产生额外
`OR 1=1` token，从而被拒绝。配置必须与真实数据库会话一致。

## 未声明方言审计

```go
audit, err := sqlguard.DetectDialectAmbiguity(
    `SELECT 1 /*!50000 UNION SELECT 2*/`,
    sqlguard.WithMySQLVersionParts(8, 0, 0),
)
if err != nil {
    panic(err)
}
if audit.Ambiguous {
    // 词法走私告警：PostgreSQL 将内容视为注释，MySQL 会展开 UNION。
}
```

`Analyze` 适用于没有预注册模板的 WAF 初步筛查；它还能报告堆叠语句、UNION
分支和 `OR 1=1` 一类恒真分支。精确的放行策略应使用 `Guard.Check`/`Compare`，
因为合法模板本身可以包含 UNION 或恒真表达式。

```go
analysis, err := sqlguard.Analyze(query, sqlguard.Config{})
if err == nil && !analysis.Safe {
    // analysis.Findings 包含 dialect_ambiguity 等稳定 code。
}
```

## 关键类型

- `Lex`/`Tokenize`：返回全部 token，包括注释。
- `Normalize`：返回忽略注释的规范化 token。
- `Parse`/`ParseWithConfig`：校验语句边界和括号，并生成 `ParsedQuery`。
- `CompileTemplate`：预编译单语句模板。
- `Compare`/`ValidateQuery`：执行模板结构同构校验。
- `Guard`：并发安全模板注册表，未知模板 fail closed。
- `DetectDialectAmbiguity`：PostgreSQL/MySQL 跨方言分歧审计。
- `Analyze`：无模板启发式筛查。

## 测试矩阵

运行：

```sh
go test ./...
go vet ./...
```

`matrix_test.go` 覆盖：

| 类别 | 恶意拓扑/合法输入 | 预期 |
| --- | --- | --- |
| 美元定界逃逸 | 提前闭合 `$tag$` 后追加 `OR 1=1` | 拒绝 |
| 美元定界数据 | `$tag$...$tag$` 内含分号/注释 | 作为单字面量放行 |
| 嵌套注释闭合差 | MySQL 在首个 `*/` 闭合后堆叠 DROP | 拒绝 |
| 嵌套注释语义 | PostgreSQL 外层注释吞掉相同尾随文本 | 放行 |
| 条件注释注入 | `/*!50000 UNION SELECT ...*/` | 按目标版本展开/拒绝 |
| 反斜杠吞引号 | 默认 MySQL 下为单字符串 | 放行 |
| 反斜杠吞引号 | `NO_BACKSLASH_ESCAPES` 下产生 `OR 1=1` | 拒绝 |
| 合法复杂查询 | CTE、JOIN、子查询、CASE、多占位符 | 放行 |
| 合法参数值 | 字符串内容含 `'; DROP ... --` | 放行（仍是单字面量） |

## 边界

- 这是面向代理前置校验的 SQL 子集解析器，不执行数据库语法/权限/函数解析。
- 模板必须恰好包含一条非空语句；注释和空白不计入结构。
- 模板占位符替换仅接受单个值字面量（以及带符号数字），不接受表达式、函数、子查询或列表。
- MySQL `ANSI_QUOTES` 不是默认行为；本包按默认 MySQL 规则将双引号解释为字符串。
- 生产配置必须固定方言、MySQL 目标版本和 `NO_BACKSLASH_ESCAPES`，不能按请求动态猜测。
