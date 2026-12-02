广域网 SDN 流量工程控制器通过 PCEP（Path Computation Element Communication Protocol，RFC 5440 与有状态扩展 RFC 8231 / RFC 8281）集中调度骨干网 LSP。在多租户控制面环境下，若 PCEP 协议解析与会话状态机对对象强制标志（P/I 位）、LSP 委派权（Delegation）或 XRO 排斥约束核验疏漏，异常网元就能越权下发 `PCUpd` 篡改他人委派的隧道，或借构造违规 `ERO` 绕过合规避让区。请为 SDN 控制器接入层实现一个可导入的 Go PCEP 安全核验包，仅使用 Go 标准库。

帧解码器先核验 4 字节 PCEP 公共头（Version=1、Flags=0、Message Type 覆盖 Open=1/Keepalive=2/PCReq=3/PCRep=4/PCNtf=5/PCErr=6/Close=7/PCRpt=10/PCUpd=11/PCInitiate=12、16 位 Message Length 须为 4 的倍数且精确匹配帧长），随后解析 4 字节公共对象头（Object-Class、4 位 OT、2 位保留须为 0、P 位 Processing-Rule、I 位 Ignore、16 位 Object Length 须 >= 4 且为 4 的倍数、不越出报文边界）。针对未知对象或不支持的 Class/OT，若 `P=1` 必须严格拒收并返回对应 `PCErr` 错误类型与错误值（Error-Type 3/4），禁止静默忽略；在请求与更新报文中若检测到非法置位的保留位或截断对象亦须立刻阻断。

有状态委派安全机跟踪每个 PCC 会话的 `OPEN` 协商能力（含 `STATEFUL-PCE-CAPABILITY` TLV 的 U/I 标志），并按 `(租户/PCC 身份, PLSP-ID 20位)` 维护 LSP 归属与委派状态：1）`PCUpd` 与 `PCInitiate` 携带的 `SRP` 对象中 32 位 `SRP-ID-number` 绝不允许为 `0` 或 `0xFFFFFFFF`（RFC 8231 §7.2 仅允许无请求关联的 `PCRpt` 使用 `SRP-ID=0`），且同一会话内禁止重放未闭环的 `SRP-ID`；2）仅允许对已由对应 PCC 通过 `PCRpt` 显式置位 `D=1`（Delegate）且归属同一租户的 `PLSP-ID` 执行 `PCUpd`，拦截跨会话、未委派或 `PLSP-ID=0` 保留值的越权更新；3）`PCInitiate` 创建新 LSP 时禁止复用已存在的 `PLSP-ID` 或冲突的 `SYMBOLIC-PATH-NAME`。

路径策略核验模块同时解析 `ERO`（Explicit Route Object）与 `XRO`（Exclude Route Object，含 F 失败位与前缀/AS 排斥子对象）：检验 `ERO` 每一跳均不得落入该租户生效的 `XRO` 强制排斥前缀或禁止穿越的 AS 集合，并检测显式跳环路，防止策略绕过。

提供清晰的会话管理、委派表与报文核验 Go 接口，配套离线 `go test` 单元测试，覆盖正常 Open→PCRpt 委派→PCUpd 流程、P=1 未知对象拒绝、`SRP-ID=0` 违规拦截、未委派/跨租户 `PLSP-ID` 劫持阻断以及 ERO 违反 XRO 排斥约束检测。
