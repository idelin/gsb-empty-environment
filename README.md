运营商国际漫游信令防火墙（STP / SS7-over-IP 网关）在承载 M3UA（RFC 4666）信令时，常面临漫游伙伴侧的跨租户路由上下文伪造、绕过 ASP 状态机直发 DATA 报文以及伪造归属点码（OPC/DPC）发起未授权 SCCP/MAP 查询的风险。请为信令防火墙转发引擎构建一套可嵌入的 C++17 M3UA 协议核验库，零第三方依赖，满足 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译。

解析器先校验 8 字节 M3UA 公共头：Version=1、Reserved=0、Message Class（覆盖 MGMT=0、Transfer=1、SSNM=2、ASPSM=3、ASPTM=4、RKM=9）、Message Type 以及 32 位 Message Length（须为 4 字节对齐、不少于 8 字节且严格等于报文总字节数）。随后迭代解码可变长 TLV 参数（16 位 Tag、16 位 Length 含 4 字节头、Value 与 0–3 字节补齐填充）：强制要求 `Length >= 4`、填充字节必须全为 `0x00`、参数总占长不得越出 Message Length，同时禁止同一报文中重复出现单实例必选参数（如 `Protocol Data` 0x0210、`Network Appearance` 0x0200、`Traffic Mode Type` 0x000B）以防参数走私。

ASP 状态机按 `(对端连接标识, Routing Context)` 严格跟踪状态变迁：`ASP-DOWN → ASP-INACTIVE`（须先完成 ASPUP / ASPUP-ACK）、`ASP-INACTIVE → ASP-ACTIVE`（须完成 ASPAC / ASPAC-ACK 并核对 Traffic Mode Type 与本地配置无冲突，禁止从 Override 降级或冲突切换为 Loadshare/Broadcast）；收到 ASPDN 或 ASPIA 时立即收回活跃状态。任何在目标 Routing Context 尚未进入 `ASP-ACTIVE` 时送达的 Transfer DATA（Class=1, Type=1）报文必须立刻阻断。

针对业务隔离与防伪造，须深度解析 `Protocol Data`（0x0210）中的 OPC（32 位）、DPC（32 位）、SI（Service Indicator，如 SCCP=3、ISUP=5）、NI（Network Indicator）、MP、SLS 与上层 User Data，结合 `Routing Context`（0x0006）与 `Network Appearance`（0x0200）执行多维租户策略表核验：拒绝借用其他 Application Server 的 Routing Context、阻断未在伙伴白名单内的 OPC/DPC/SI 组合（如仅授权 ISUP 的链路偷渡 SCCP 漫游定位信令），并核验 SSNM（DUNA/DAVA）告警仅可影响其归属 Network Appearance 下的受管点码。

提供 ASP 关联管理、租户策略配置与单包核验接口，附带构建配置与离线单元测试，覆盖完整 ASPUP→ASPAC→DATA 状态流转、未激活直发 DATA 阻断、非零填充与重复参数走私、跨租户 Routing Context 注入及越权 OPC/SI 过滤。
