5G 核心网 UPF 在 N3 与 N9 接口终结海量基站隧道时，漫游互联边界常面临恶意构造的 GTPv1-U 报文：攻击者既可能利用畸形扩展头链诱发死循环或越界读取，也可能伪造他人 TEID、篡改 PDU Session Container 中的 QFI 标记，或冒充合法对端发送 End Marker 与 Error Indication 强行拆链。请为 UPF 数据面解封装路径编写一套可嵌入的 C++17 GTP-U（3GPP TS 29.281）安全核验库，全零第三方依赖，满足 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 严格编译要求。

解析器须精确处理 GTPv1-U 8 字节强制头（Version=1、PT=1、Spare=0、E/S/PN 标志位、Message Type、16 位 Length 及 32 位 TEID）。特别注意 TS 29.281 中 Length 字段不含强制 8 字节头，但包含当 E/S/PN 任一位为 1 时紧随其后的 4 字节可选头（Sequence Number、N-PDU Number、Next Extension Header Type）、全部扩展头以及最终载荷；若报文实际长度与 `8 + Length` 不符、或 E/S/PN 全为 0 却存在多余未声明扩展头，须立即拦截。当 E=1 时迭代解析扩展头链：每个扩展头首字节为以 4 字节为单位的长度字段 `ext_len`（`ext_len == 0` 必须判为非法以阻断死循环），末尾字节为 `next_ext_type`（0x00 表示终止），链长超出剩余报文长度或超过策略允许的最大跳数时拒绝。须深度解析 `PDU Session Container`（0x85，提取 PDU Type、6 位 QFI 与 RQI/PPP 标志）、`UDP Port`（0x40）与 `PDCP PDU Number`（0xC0），并禁止同一类扩展头重复走私。

安全策略引擎按租户维度维护活跃隧道表，绑定 `(TEID, 合法对端 IPv4/IPv6, 允许的 QFI 集合, 方向 UL/DL)`：对于 G-PDU（0xFF），不仅校验 TEID 与源 IP、QFI 归属一致，还须阻断内层载荷继续嵌套发往非授权地址的 GTP-in-GTP 封装，并拒绝内层 IP 源地址超出该会话分配网段的越权注入；对于信令类消息（Echo Request/Response、Error Indication 26、End Marker 254），严格要求 TEID 为 0（End Marker 除外须匹配活跃隧道且仅接受授权控制面/源基站 IP），防止未授权节点伪造拆链。

请提供清晰的隧道表管理与数据面核验 C++ 接口，配套构建配置与离线单元测试套件，覆盖多跳扩展头合法解析、零长度扩展头死循环拦截、Length 截断与尾部走私、跨租户 TEID/QFI 注入、伪造 End Marker 阻断以及 GTP-in-GTP 嵌套拦截场景。
