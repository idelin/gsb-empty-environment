高敏感支付与资金划转资源服务器需要集成一个纯 Go 标准库实现的可导入鉴权中间件包，按 RFC 9470（OAuth 2.0 Step-Up Authentication Challenge Protocol）执行分级认证上下文评估与步进重认证核验。包需根据目标接口策略（允许的有序 acr 认证等级集合及 max_age 最大认证时效）核对当前已验签身份凭据的 acr、amr 与 auth_time 声明：当认证等级不足或距 auth_time 超出 max_age 时，阻断业务请求并构造规范的 HTTP 401 WWW-Authenticate 挑战头（包含 error="insufficient_user_authentication"、acr_values 与 max_age，并对参数值执行 RFC 9110 引号转义防响应头注入）。在客户端完成步进重认证后，校验器须核实新凭据满足目标 acr 下限、auth_time 严格大于挑战签发基准且 sub 与原会话一致，拒绝旧凭据重放、acr 等级降级、跨账户会话切换及负值或溢出 auth_time 篡改。交付 Go 包源码与单元测试，覆盖挑战头构造、步进升级通过、旧凭据重放与降级绕过拦截。

---

## 交付实现

可导入包位于 `stepup/`，导入路径 `formal.local/w05-f5a836c0bc/stepup`，仅依赖 Go 标准库（`go.mod` 无第三方依赖）。

- `stepup/policy.go`：`Policy`（有序 `ACRValues` 等级阶梯、可选 `MinACR` 下限、`MaxAge`、可选 `RequiredAMR`、时钟偏移）、策略校验与 ACR 排名。
- `stepup/claims.go`：已验签凭据 `Claims`（`sub`/`acr`/`amr`/`auth_time`）、`ParseClaimsJSON`、`ClaimsFromMap` 与负值/溢出安全的 `ParseAuthTime`。
- `stepup/challenge.go`：RFC 9470 `Bearer` 挑战构造、RFC 9110 quoted-string 转义（转义 `"`/`\` 并中和 CR/LF 等控制字节，防响应头注入）、挑战头解析。
- `stepup/evaluate.go`：`Evaluate` 纯评估核心（ACR 下限、`max_age` 边界、`auth_time` 范围与溢出安全运算）。
- `stepup/verify.go`：`VerifyStepUp` 步进重认证核验——`sub` 绑定原会话、`auth_time` 严格大于挑战签发基准、ACR 满足下限、时效与 AMR 策略；拒绝重放、降级、跨账户与时间篡改。
- `stepup/store.go`：并发安全的 `ChallengeStore` 一次性票据与 `StepUpVerifier`。
- `stepup/middleware.go`：`net/http` 中间件 `NewMiddleware(policy, extractor).Wrap(handler)`，不满足策略时阻断业务并返回 401 与规范 `WWW-Authenticate`。
- `stepup/*_test.go`：38 个顶层测试/示例（含表驱动子用例），覆盖挑战头精确构造与注入转义、步进升级通过、旧凭据/同秒重放、ACR 降级与未知等级拦截、跨账户切换、负/溢出 `auth_time`、HTTP 端到端全流程与票据流；`stepup/example_test.go` 为可执行示例。

验证命令：

```sh
go test ./... -count=1
go test ./... -race
go vet ./...
gofmt -l stepup/
```

接线方式与完整用法见 `stepup/doc.go` 包注释和 `stepup/example_test.go`。
