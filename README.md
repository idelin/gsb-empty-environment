# mailauth

`mailauth` 是一个仅依赖 Go 标准库的入站邮件认证包，覆盖 RFC 5322 原始字节解析、
RFC 6376 DKIM 验签和 RFC 7489 DMARC 对齐决策。包本身不执行 DNS、SPF 查询或网络
I/O；SPF 结果、DKIM 公钥和 DMARC 记录由网关在调用前解析后传入。

## 安全模型

- 邮件头/体严格按 CRLF 切分，`HeaderField.Raw` 保留折叠头及原始字节，字段顺序不变。
- `From:` 必须恰好出现一次，且只能包含一个合法邮箱；显示名/注释内嵌地址、显式空显示名、
  group 语法、多邮箱列表和重复单例头均会产生 critical finding。
- DKIM 支持 `simple`/`relaxed` 的头体规范化、RSA-SHA256、Ed25519-SHA256、折叠 `b=`、
  `h=` 逆序自底向上消费头字段，以及 RFC 6376 的空头（oversigning）语义。
- `l=` 截断签名即使 `b=` 与 `bh=` 均验证成功，也会被标记
  `BODY_LENGTH_TRUNCATION_ATTACK`，且不能成为可信 pass。
- 对未完全被 `h=` 覆盖的重复 `From:`/`Subject:`/`Sender:`/`Reply-To:` 等敏感头，
  标记 `HEADER_OVERSIGNING_ATTACK`。
- DMARC 使用 strict/relaxed 标识符对齐；`sp=` 对组织域子域生效；无 DMARC 记录时
  认证信息仍记录，但最终 disposition 为 `none`。
- 结构化走私或截断/oversigning 攻击会让联合引擎强制返回 `reject`，即使发布策略是
  `p=none`。

## 快速使用

```go
package main

import (
	"crypto"
	"fmt"
	"time"

	mailauth "formal.local/w29-6fd757e2c5"
)

func gateway(raw []byte, spf mailauth.SPFResult, dmarcText string, keys map[string]crypto.PublicKey) {
	record, err := mailauth.ParseDMARCRecord(dmarcText)
	if err != nil {
		panic(err)
	}

	result, err := mailauth.Authenticate(raw, mailauth.AuthenticateOptions{
		Now:         time.Now(),
		SPF:         spf,
		DMARC:       record,
		KeyResolver: mailauth.MapKeyResolver(keys),
	})
	if err != nil {
		panic(err)
	}
	fmt.Println(result.Action) // pass / none / quarantine / reject
}
```

也可以分步调用：

```go
message, err := mailauth.ParseMessage(raw)
audit := mailauth.AuditMessage(message)

dkimResults := mailauth.VerifyAllDKIM(message, keyResolver, time.Now())
for _, result := range dkimResults {
	// result.Pass 仅在密码学校验、bh= 和攻击检查都通过时为 true。
}

policy, err := mailauth.ParseDMARCRecord("v=DMARC1; p=reject; adkim=s; aspf=r")
dmarc := mailauth.EvaluateDMARC(mailauth.DMARCInput{
	FromDomain: audit.FromDomain,
	Record:     policy,
	SPF:        spf,
	DKIM:       dkimResults,
})
```

## 关键结果字段

- `DKIMResult.SignatureValid`：仅表示 `b=` 密码学校验通过。
- `DKIMResult.BodyHashValid`：`SHA-256(canon_body)`（含 `l=` 前缀语义）与 `bh=` 一致。
- `DKIMResult.Pass` / `.Trusted`：仅在没有过期、弱算法、截断或 oversigning 攻击时通过。
- `DKIMResult.AttackCodes`：稳定攻击代码，包括
  `BODY_LENGTH_TRUNCATION_ATTACK`、`HEADER_OVERSIGNING_ATTACK`。
- `DMARCEvaluation.Action`：`pass`、`none`、`quarantine`、`reject`。
- `AuthenticationResult.Findings`：聚合解析、DKIM、DMARC 和最终处置诊断。

## 公共后缀

`OrganizationalDomain` 使用内置的公共后缀规则表计算组织域。单标签 TLD 默认作为公共后缀，
并内置常见多级后缀（如 `co.uk`、`com.au`、`co.jp`、`com.br`、`example.co.uk` 场景）。
如需覆盖完整 IANA PSL 的私有后缀，可在调用方替换/扩展该规则表。

## 测试

```sh
go test ./...
go vet ./...
```

测试使用运行时生成的 RSA-2048 与 Ed25519 密钥，覆盖：

- RSA/Ed25519 的 `simple`/`relaxed` 合法验签与篡改失败；
- 双 `From:` 头及全签名 oversigning 防护；
- 未签名重复 `Subject:` 检测；
- `l=` 截断后追加钓鱼正文；
- 过期签名、`rsa-sha1` 降级拒绝；
- DMARC strict/relaxed、`sp=`、无记录和公共后缀边界。
