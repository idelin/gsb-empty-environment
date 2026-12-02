大型多租户数据中心二层汇聚网络采用 TRILL（Transparent Interconnection of Lots of Links，RFC 6325 与细粒度标签扩展 RFC 7172）在 RBridge 节点间进行等价多路径帧转发。一旦某台接入交换机失陷或端口被旁路接入，攻击者便能伪造保留昵称（Reserved Nickname）、在多播分发树中绕过反向路径转发（RPF）检查诱发广播风暴，或通过篡改 Critical 扩展选项与 Fine-Grained Label（FGL）实施跨租户二层逃逸。需要为 RBridge 转发面收包路径构建一套可嵌入的 C++17 TRILL 安全核验库，零第三方依赖，满足 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译。

帧解码器先剥离外层以太网头与可选 802.1Q 外层 VLAN 标签，校验 EtherType 严格为 `0x22F3`（TRILL 数据帧），并核对链路层源 MAC 属于该入接口已认证的直连邻接 RBridge。随后按大端序解析 6 字节基础 TRILL 头：2 位 Version（须为 0）、2 位 Reserved（须为 0）、1 位 Multi-destination（M 位）、5 位 Op-Length（以 4 字节为单位表示可选头长度）、6 位 Hop Count（收到 `Hop Count == 0` 必须立刻丢弃）、16 位 Egress Nickname 与 16 位 Ingress Nickname。根据 RFC 6325 §3.7，必须拦截使用非法保留昵称（`0x0000`、`0xFFC0`–`0xFFFF`）作为单播 Ingress/Egress 或多播 Ingress 的帧，且单播帧（M=0）中 Ingress 与 Egress 昵称不得相同。

当 `Op-Length > 0` 时，须解析 RFC 7179 扩展选项标志字（前 4 字节含 `CHbH`、`CItE` 及 Flow/Alert 扩展位）与后续可选 TLV：若置位 `CHbH`（Critical Hop-by-Hop）但存在本节点不支持的逐跳关键选项，Transit 与 Egress 节点均须直接拒绝；若置位 `CItE`（Critical Ingress-to-Egress）且本节点为 Egress 却不支持对应端到端选项，同样拒绝；严禁选项长度越出 `Op-Length * 4` 边界或出现非 4 字节对齐截断。

安全隔离与防环引擎维护拓扑转发表与多播分发树表：1）单播帧（M=0）校验外层目的 MAC 须指向本节点接口 MAC 且 `Ingress Nickname` 与该入接口上游可达路径策略一致，防止单播昵称冒充；2）多播帧（M=1）强制执行 RFC 6325 §4.5.2 双向验证——核对 `Egress Nickname` 确为已授权的合法分发树根（Distribution Tree Root），并对 `(Tree Root, Ingress Nickname, 入接口)` 执行严格反向路径转发（RPF）检查，阻断从非期望邻接端口注入的伪造多播与二层反射风暴；3）解封装内层以太网头时，严格区分传统 12 位 Inner VLAN（TPID `0x8100`）与 RFC 7172 24 位 FGL（连续双标签 `0x893B` + `0x893B`），校验内层租户标签归属对应 `Ingress Nickname` 授权租户集合且内层帧不得再次嵌套 `0x22F3`（阻断 TRILL-in-TRILL 逃逸）。

对外提供邻接表、分发树 RPF 表、租户 FGL 策略与单帧核验接口，配套构建配置与离线单元测试，覆盖单播/多播正常转发与解封装、保留昵称与 `Hop Count=0` 拦截、`CHbH`/`CItE` 未知关键选项拒绝、多播 RPF 失败阻断、跨租户 FGL 越权与 TRILL-in-TRILL 嵌套拦截。
