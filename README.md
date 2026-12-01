企业域控安全审计服务与 Kerberos 代理需要在放行服务票据（ST）与跨林转介票据（TGT）前，调用一个可导入服务进程的纯 Go 标准库 MS-PAC 安全核验包（无第三方依赖），直接解析原始 PAC 二进制缓冲区，阻断银票（Silver Ticket）、NoPac（CVE-2021-42287）冒充与跨域 ExtraSids 提权攻击。包内须实现：1）解析 `PACTYPE` 头部（`cBuffers`/`Version=0`）与全部 `PAC_INFO_BUFFER` 目录项（校验 8 字节对齐、偏移与长度互不重叠且不越界，拒绝重复关键缓冲区类型），提取 `LOGON_INFO (1)`、`PAC_SERVER_CHECKSUM (6)`、`PAC_PRIVSVR_CHECKSUM (7)`、`PAC_CLIENT_INFO (10)`、`PAC_ATTRIBUTES_INFO (16)` 与 `PAC_REQUESTOR_SID (17)`；2）实现 HMAC-SHA1-96-AES128/AES256（RFC 3962，使用 Go 标准库 `crypto/aes`/`crypto/hmac`/`crypto/sha1` 完成 DK 密钥派生）校验：将 `PAC_SERVER_CHECKSUM` 与 `PAC_PRIVSVR_CHECKSUM` 签名位归零后验证服务签名覆盖完整 PAC、再验证 KDC 签名覆盖 `PAC_SERVER_CHECKSUM` 的签名值，阻断持有服务密钥伪造 PAC 却无法伪造 KDC 签名的银票攻击；3）解码 `PAC_CLIENT_INFO`（`ClientId` FILETIME 与 UTF-16LE 用户名）与 `PAC_REQUESTOR_SID`（二进制 Windows SID 结构），强制核对其与票据 `cname`/`authtime` 及策略要求的主体 SID 一致（阻断 NoPac 同名机器账户冒充），并对 `KERB_VALIDATION_INFO` 中的 `ExtraSids` 与 `ResourceGroupIds` 执行跨域 SID Filtering（拦截非信任域前缀或高危内置特权 RID 如 `519` Enterprise Admins / `512` Domain Admins 被跨林注入）；4）编写 Go 单元测试覆盖合规 PAC 双签名验签、银票伪造 KDC 签名拦截、缓冲区重叠走私、NoPac 主体不一致及跨域注入 RID 519 SID 拦截。

---

## 交付实现：`pac` 包

纯 Go 标准库（仅 `crypto/aes`、`crypto/hmac`、`crypto/sha1`、`crypto/md5`、`encoding/binary` 等），无任何第三方依赖，模块路径 `formal.local/w02-ac3c5e0d6f/pac`。

**源码结构**
- `pac/parse.go`：`PACTYPE`/`PAC_INFO_BUFFER` 解析与全部结构校验（`Version=0`、8 字节对齐、目录容纳、越界、两两不重叠、关键类型去重）。
- `pac/checksum.go`：RFC 3962 HMAC-SHA1-96-AES128/256（含 RFC 2202 向量校验的截断原语）、RFC 3961/3962 `DK`/usage-17 派生、PBKDF2-HMAC-SHA1 与 `crypto/aes` 密钥校验；附带 RC4-HMAC-MD5 兼容路径。
- `pac/logon.go`：`KERB_VALIDATION_INFO`（`LOGON_INFO`）扁平 NDR 解码：6 个 FILETIME、6+3 个 `RPC_UNICODE_STRING`、`GroupIds`、`UserSessionKey`、内联 `LogonDomainId`、`ExtraSids`（`KERB_SID_AND_ATTRIBUTES`）、`ResourceGroupDomainSid` 与 `ResourceGroupIds`，全部偏移经边界检查。
- `pac/client.go`：`PAC_CLIENT_INFO`（FILETIME `ClientId` + `NameLength` + UTF-16LE `Name`）、`PAC_ATTRIBUTES_INFO`、`PAC_SIGNATURE_DATA` 解码。
- `pac/sid.go` / `pac/filter.go`：二进制 Windows SID 解析/格式化/序列化，以及跨域 SID 过滤策略（信任域前缀 + 512/519/544 等高危 RID 守卫）。
- `pac/verify.go`：`Verify` 一体化放行闸门与 `VerifySignatures` 双签名链；`Violation` 携带可 `errors.Is` 分类的哨兵错误。

**服务进程集成示例**

```go
import "formal.local/w02-ac3c5e0d6f/pac"

report, err := pac.Verify(
    rawPAC, // 票据 authorization-data 中 AD-WIN2K-PAC 的原始字节
    pac.KeySet{ServiceKey: serviceLongTermKey, KDCKey: krbtgtKey}, // 16/32 字节 AES 密钥
    pac.TicketContext{
        CName:       ticketCName,                 // 票据 cname（机器账户含结尾 '$'）
        AuthTime:    ticketAuthTime,              // Kerberos authtime
        ExpectedSID: directoryPrincipalSID,      // 策略/目录解析的主体 SID
    },
    &pac.Policy{
        SIDFilter: pac.DefaultSIDFilterPolicy().
            TrustDomain(trustedDomainSID).       // 显式信任的域/林前缀
            TrustPrefix("S-1-5-21-..."),
        RequireRequestorSID: true,
        MaxTimeSkew:         5 * time.Minute,
    },
)
if err != nil {
    // errors.Is(err, pac.ErrKDCSignature)      -> Silver Ticket
    // errors.Is(err, pac.ErrPrincipalBind)     -> NoPac / 主体不一致
    // errors.Is(err, pac.ErrBufferOverlap)     -> 缓冲区走私
    // errors.Is(err, pac.ErrSIDFilter)         -> 跨域 ExtraSids/ResourceGroupIds 注入
    // 拒绝放行 ST/TGT 并记录审计事件。
}
_ = report // 解码后的 Logon/Client/RequestorSID 与逐条 SID 过滤决策
```

**测试与验证**

```bash
go vet ./...
go test -count=1 ./...        # 21 个测试函数（含子测试）全部通过
go test -race ./pac/          # 竞态检测通过
CGO_ENABLED=0 go build ./...  # 纯标准库可静态构建
```

关键测试映射：`TestVerify_CompliantPAC_DualSignature`（AES128/AES256 合规双签名）、`TestSilverTicket_ForgeKDCShortSignatureRejected`（银票 KDC 签名伪造拦截）、`TestParse_OverlappingBuffersSmuggling`（重叠走私）、`TestNoPac_PrincipalMismatch`（`DC01` vs `DC01$`/RID 1107 vs 1001 主体不一致）、`TestCrossForest_RID519ExtraSIDBlocked`（跨林 RID 519/512 注入与 ResourceGroupIds 展开过滤）。测试内的 `builder_test.go` 按 MS-PAC 二进制布局构造真实结构的 PAC 并走同一签名链，覆盖“构造—解析—验签—绑定—过滤”全链路。
