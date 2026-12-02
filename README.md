分布式并行文件系统存储前端采用 ONC RPC（RFC 5531）承载 RPCSEC_GSSv3（RFC 7861）多主体复合安全上下文与强制访问控制标签。在多租户存储接入场景下，攻击者可能借由 TCP Record Marking 零长分片耗尽内存、重放窗口外旧序号、`service` 安全级别降级（从隐私加密降为无保护），或在 `RPCSEC_GSS3_CREATE` 阶段伪造父上下文未授权的安全标签与特权断言实现越权访问。请为存储前端 RPC 鉴权网关开发一个可导入的 Go 核验包，零外部依赖，仅使用 Go 标准库。

底层帧组装器先处理 ONC RPC Record Marking（32 位大端分片头：最高位为 Last-Fragment 标志，低 31 位为分片长度），强制拦截非末片长度为 0 的慢速耗尽攻击、单消息总长超过策略上限以及 XDR 4 字节对齐填充字节非零的畸形帧。随后按 XDR 解码 RPC Call 头（`xid`、`mtype=0`、`rpcvers=2`、`prog`、`vers`、`proc`），校验 Credential Flavor 必须为 `6`（`RPCSEC_GSS`），并解析 `rpc_gss_cred_t`（`version=3`、`gss_proc` 覆盖 DATA=0/INIT=1/CONTINUE_INIT=2/DESTROY=3/CREATE=4/LIST=5、`seq_num`、`service` 覆盖 NONE=1/INTEGRITY=2/PRIVACY=3、`handle`）及随后的 Verifier。

核心密码学与防重放逻辑通过调用方注入的 MIC/Wrap 校验回调协同运行：1）严格执行 RFC 2203 / RFC 7861 规定，`seq_num > 0x80000000`（`MAXSEQ`）一律判为非法；每个活跃 `handle` 维护可配置宽度的滑动防重放位图窗口，任何重复或落后于窗口下界的 `seq_num` 必须在进入业务载荷解包前直接拒绝；2）强校验 `service` 等级不得低于该上下文或复合断言所要求的最低安全级别（例如策略要求 `PRIVACY` 时拒绝 `INTEGRITY` 或 `NONE` 降级），且 Verifier MIC 必须覆盖精确的 XDR 编码 RPC Call 头字节；3）收到 `DESTROY` 时须核验有效 `seq_num`、匹配原 `handle` 及合法 Verifier，防止未授权客户端拆毁他人上下文。

针对 RFC 7861 `RPCSEC_GSS3_CREATE` 复合上下文创建，须解析父句柄、Channel Bindings 摘要及 Assertion 列表（重点支持 `Label Assertion`、`Privilege Assertion` 与 `Multi-Principal Assertion`）：校验父句柄处于已建立且未撤销状态、Channel Bindings 与当前传输通道摘要一致、子上下文申请的安全标签与特权集合严格属于父主体授权闭包子集，且 `Multi-Principal` 必须提供有效内部主体证明；任何越权声明或未绑定父句柄的孤立断言一律阻断。

导出上下文注册表、Record Marking 组装与 RPCSEC_GSSv3 核验 Go 接口，随包提供离线 `go test` 单元测试，覆盖正常多片重组与复合上下文创建、零长分片与非零 XDR 填充拦截、`MAXSEQ` 与滑动窗口重放阻断、`service` 降级拒绝、越权 Label/Privilege 断言拦截以及伪造 `DESTROY` 防御。
