# `usm` — RFC 3414 SNMPv3 USM 安全模型

仅使用 Go 标准库实现的可导入包：

```go
import "prescreen.local/ps-a3b6ab2dd9/usm"
```

## 实现范围

- RFC 3414 Appendix A 密码扩展：密码按重复方式填充至 `1,048,576` 字节后做摘要。
- HMAC-SHA-256 认证配置：
  - `Ku = SHA-256(passwordExpansion(password))`
  - `Kul = SHA-256(Ku || EngineID || Ku)`，即 RFC 3414 的 EngineID 本地化信封；SHA-256 口径与 RFC 7860 一致。
  - USM 摘要为 `HMAC-SHA256(Kul, msgAuthenticationParameters 置零后的完整消息)`，保留完整 32 字节。
  - 另提供 `LocalizeKeyHMACSHA256` 与 `DeriveLocalizedKeyHMACSHA256`，用于明确要求 `HMAC-SHA256(Ku, EngineID)` 多样化的部署；默认 Agent/Discovery 管线仍使用上述 RFC 信封。
- `authNoPriv` 与 `authPriv` 的 BER 消息编码、认证字段偏移定位、置零计算、回填和常量时间校验。
- `AES-128-CFB`（RFC 3826 IV：`EngineBoots || EngineTime || salt`）与 `CBC-DES`（RFC 3414 pre-IV XOR salt）隐私变换。
- Authoritative 代理角色：
  - `2147483647` boots 闩锁；
  - boots 不一致或落后立即计入并返回 `usmStatsNotInTimeWindows`；
  - 同 boots 下时间差严格大于 `150` 秒才拒绝，边界 `150` 秒接受；
  - 报告携带精确 OID 和递增 Counter32，并可使用已知用户密钥签名为 `authNoPriv` 报告。
- Non-Authoritative 管理端角色：缓存远端 EngineID、boots、time 和 `latestReceivedEngineTime`；只在指示值更新时推进，防止时钟回滚；处理报告并生成同步后的下一次请求时序。
- 未知 EngineID 发现：空 EngineID/空用户名的 `noAuthNoPriv` 请求 → `usmStatsUnknownEngineIDs` 报告；随后使用已知 EngineID 和零 boots/time 发送认证同步探针 → `usmStatsNotInTimeWindows` 报告。
- 可选 `ReplayCache` 阻止时间窗内字节级相同重放；超过窗口的重放由时间窗报告拦截。

## 主要入口

- 密钥：`DeriveLocalizedKeySHA256`、`PasswordToKeySHA256`、`LocalizeKeySHA256`、`HMACSHA256`。
- 线格式：`Message.Marshal`、`Message.MarshalSigned`、`ParseMessage`、`AuthenticateWire`、`VerifyWire`、`SecurityParameters`。
- 时间窗：`AuthoritativeWindow.Check`、`NonAuthoritativeSync.ApplyReport`、`ManualClock`。
- 控制面：`Agent.NewAgent`、`Agent.AddPasswordUser`、`Agent.HandleWire`、`Agent.Reconfigure`。
- 发现流程：`DiscoveryClient.BuildEngineIDRequest`、`LearnEngineID`、`BuildTimeSyncRequest`、`HandleTimeSyncReport`、`ReadyTiming`。

`Agent` 不做网络 I/O；调用方负责把 `Result.ReportWire` 或请求 `[]byte` 通过实际传输发送。

## 验证

```sh
go test ./usm -count=1 -v
go test ./... -count=1 -race
go vet ./...
```

测试包含：

- RFC 3414 `maplesyrup` + EngineID `000000000000000000000002` 的 MD5/SHA-1 已知向量，以及同参数 SHA-256/RFC 7860 派生向量；
- HMAC-SHA-256 RFC 4231 已知向量和 1 MiB 密码扩展长度；
- `149/150/151` 秒、未来漂移、boots 落后/超前和 `2147483647` 闩锁边界；
- Non-Authoritative 更新、回滚、旧报告和重启重新同步；
- 认证字段置零回填、非认证字节不变、载荷/摘要篡改和错误密钥；
- AES/DES 加解密往返与错误 IV；
- 发现、时间同步、`authNoPriv`、`authPriv`、过期重放、篡改和即时重放的端到端流水线。
