大型多租户数据中心二层汇聚网络采用 TRILL（Transparent Interconnection of Lots of Links，RFC 6325 与细粒度标签扩展 RFC 7172）在 RBridge 节点间进行等价多路径帧转发。一旦某台接入交换机失陷或端口被旁路接入，攻击者便能伪造保留昵称（Reserved Nickname）、在多播分发树中绕过反向路径转发（RPF）检查诱发广播风暴，或通过篡改 Critical 扩展选项与 Fine-Grained Label（FGL）实施跨租户二层逃逸。需要为 RBridge 转发面收包路径构建一套可嵌入的 C++17 TRILL 安全核验库，零第三方依赖，满足 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译。

帧解码器先剥离外层以太网头与可选 802.1Q 外层 VLAN 标签，校验 EtherType 严格为 `0x22F3`（TRILL 数据帧），并核对链路层源 MAC 属于该入接口已认证的直连邻接 RBridge。随后按大端序解析 6 字节基础 TRILL 头：2 位 Version（须为 0）、2 位 Reserved（须为 0）、1 位 Multi-destination（M 位）、5 位 Op-Length（以 4 字节为单位表示可选头长度）、6 位 Hop Count（收到 `Hop Count == 0` 必须立刻丢弃）、16 位 Egress Nickname 与 16 位 Ingress Nickname。根据 RFC 6325 §3.7，必须拦截使用非法保留昵称（`0x0000`、`0xFFC0`–`0xFFFF`）作为单播 Ingress/Egress 或多播 Ingress 的帧，且单播帧（M=0）中 Ingress 与 Egress 昵称不得相同。

当 `Op-Length > 0` 时，须解析 RFC 7179 扩展选项标志字（前 4 字节含 `CHbH`、`CItE` 及 Flow/Alert 扩展位）与后续可选 TLV：若置位 `CHbH`（Critical Hop-by-Hop）但存在本节点不支持的逐跳关键选项，Transit 与 Egress 节点均须直接拒绝；若置位 `CItE`（Critical Ingress-to-Egress）且本节点为 Egress 却不支持对应端到端选项，同样拒绝；严禁选项长度越出 `Op-Length * 4` 边界或出现非 4 字节对齐截断。

安全隔离与防环引擎维护拓扑转发表与多播分发树表：1）单播帧（M=0）校验外层目的 MAC 须指向本节点接口 MAC 且 `Ingress Nickname` 与该入接口上游可达路径策略一致，防止单播昵称冒充；2）多播帧（M=1）强制执行 RFC 6325 §4.5.2 双向验证——核对 `Egress Nickname` 确为已授权的合法分发树根（Distribution Tree Root），并对 `(Tree Root, Ingress Nickname, 入接口)` 执行严格反向路径转发（RPF）检查，阻断从非期望邻接端口注入的伪造多播与二层反射风暴；3）解封装内层以太网头时，严格区分传统 12 位 Inner VLAN（TPID `0x8100`）与 RFC 7172 24 位 FGL（连续双标签 `0x893B` + `0x893B`），校验内层租户标签归属对应 `Ingress Nickname` 授权租户集合且内层帧不得再次嵌套 `0x22F3`（阻断 TRILL-in-TRILL 逃逸）。

对外提供邻接表、分发树 RPF 表、租户 FGL 策略与单帧核验接口，配套构建配置与离线单元测试，覆盖单播/多播正常转发与解封装、保留昵称与 `Hop Count=0` 拦截、`CHbH`/`CItE` 未知关键选项拒绝、多播 RPF 失败阻断、跨租户 FGL 越权与 TRILL-in-TRILL 嵌套拦截。

---

## 实现：`trillsec` C++17 安全核验库

零第三方依赖的可嵌入静态库，全部使用 C++17 标准库。构建目标以
`-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译，当前在 AppleClang 21
（arm64）与直接 `clang++` 命令行下均零告警通过。

### 目录结构

- `include/trillsec/types.hpp` — 协议常量、`MacAddress`、`TenantLabel`、`OptionTlv`、`DecodedFrame`、大端读写。
- `include/trillsec/error.hpp` / `result.hpp` — 稳定错误码 `TrillError` 与 `VerifyResult`。
- `include/trillsec/frame_decoder.hpp` + `src/frame_decoder.cpp` — 外层以太网/可选 802.1Q 剥离、`0x22F3` 校验、6 字节 TRILL 头位域解析、RFC 7179 选项区/TLV 严格边界解析、内层 VLAN(0x8100) 与 RFC 7172 FGL(双 `0x893B`，各 TCI 低 12 位拼成 24 位标签) 解析、TRILL-in-TRILL 检测。
- `include/trillsec/adjacency_table.hpp` — 邻接表：接口 MAC 与已认证直连邻接源 MAC。
- `include/trillsec/topology_table.hpp` — 拓扑转发表：入接口 → 上游可达 Ingress Nickname 策略，以及昵称 → 出接口路由。
- `include/trillsec/distribution_tree.hpp` — 分发树表：授权树根集合与 `(Tree Root, Ingress Nickname, 入接口)` 严格 RPF 表。
- `include/trillsec/fgl_policy.hpp` — 租户 FGL/VLAN 授权策略（按 Ingress Nickname）。
- `include/trillsec/option_capabilities.hpp` — 本节点支持的关键 HBH/I2E TLV 类型与标志位能力，并实现 CHbH/CItE 裁决。
- `include/trillsec/frame_verifier.hpp` + `src/frame_verifier.cpp` — `VerificationEngine::verify(frame, len, interface)` 单帧核验编排。
- `tests/trill_tests.cpp` — 自带迷你测试框架的 49 个离线用例（139 项断言），注册到 CTest。
- `tools/trill_check.cpp` — 读取十六进制帧文件（或 stdin）并用内置演示策略核验的 CLI；`ACCEPT` 退出 0、`REJECT` 退出 2、输入错误退出 3。

### 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
# 或直接运行：
./build/trill_tests

# 不经 CMake 的等价严格编译：
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude \
  src/error.cpp src/types.cpp src/mac_address.cpp \
  src/frame_decoder.cpp src/frame_verifier.cpp \
  tests/trill_tests.cpp -o trill_tests
```

> 本镜像中 `/usr/bin/ar` 是依赖 `xcode-select` 的 shim（无活动开发者目录时
> 报错），而 `/Library/Developer/CommandLineTools/usr/bin/ar` 可用；
> `CMakeLists.txt` 在 Apple 平台检测到该真实 archiver 时自动选用，其他平台
> 仍走 CMake 默认 PATH 查找。

### 库用法

```cpp
#include "trillsec/trillsec.hpp"

trillsec::VerificationEngine engine(/*localNickname=*/0x3001);
engine.adjacency().addInterface("eth-uplink",
    trillsec::MacAddress(0x02,0x00,0x00,0x00,0x00,0x01));
engine.adjacency().addAdjacency("eth-uplink",
    trillsec::MacAddress(0x02,0x00,0x00,0x00,0x00,0x10), /*peerNick=*/0x1001);
engine.topology().addUpstreamIngress("eth-uplink", 0x1001);
engine.trees().authorizeRoot(0x4001);
engine.trees().addRpfEntry(0x4001, 0x2002, "eth-downlink");
engine.tenants().authorizeVlan(0x1001, 100);
engine.tenants().authorizeFgl(0x2002, 0x123456);

auto result = engine.verify(frame.data(), frame.size(), "eth-uplink");
if (!result.ok()) {
    // result.error == trillsec::TrillError::MulticastRpfFailed ...
    // result.errorName() / result.message 可直接用于日志与计数器。
    dropAndLog(result.error, result.message);
}
```

### 核验裁决顺序与测试覆盖

解码层（帧内在规则）：外层头/VLAN/EtherType → TRILL 位域与 Version/Reserved/
HopCount → RFC 6325 §3.7 保留昵称与单播 Ingress≠Egress → RFC 7179 选项区
边界/TLV 对齐与关键选项语法 → 内层标签结构与 `0x22F3` 嵌套检测。

策略层（引擎）：入接口与源 MAC 邻接认证 → CHbH（任意角色）/CItE（仅 Egress）
关键选项能力裁决 → 单播外层 DA=接口 MAC 与上游 Ingress 路径策略；多播树根授权
与 `(Root,Ingress,接口)` 严格 RPF → 内层租户标签归属授权集合。

| 需求场景 | 对应用例 |
| --- | --- |
| 单播正常转发与解封装 | `test_unicast_decapsulation_accepts`、`test_unicast_transit_forward_accepts`、`test_unicast_outer_8021q_tag_accepts`、`test_decoder_extracts_base_header_fields`、`test_decoder_strips_outer_8021q` |
| 多播正常转发 + RPF + FGL 解封装 | `test_multicast_fgl_forward_rpf_accepts`、`test_multicast_second_authorized_fgl_accepts`、`test_decoder_parses_rfc7172_fgl` |
| 保留昵称拦截 | `test_reserved_ingress_nickname_zero_rejected`、`test_reserved_egress_nickname_range_rejected`、`test_reserved_multicast_ingress_rejected` |
| Hop Count=0 拦截 | `test_hop_count_zero_unicast_rejected`、`test_hop_count_zero_multicast_rejected` |
| Version/Reserved/同昵称 | `test_bad_version_rejected`、`test_bad_reserved_bits_rejected`、`test_unicast_ingress_equals_egress_rejected` |
| CHbH 未知关键选项（Transit+Egress） | `test_chbh_unknown_critical_tlv_rejected_at_egress`、`test_chbh_unknown_critical_tlv_rejected_at_transit`、`test_chbh_unsupported_flag_bit_rejected`、`test_chbh_known_critical_option_accepted` |
| CItE 未知关键选项（仅 Egress） | `test_cite_unknown_critical_tlv_rejected_at_egress`、`test_cite_known_critical_tlv_accepted_at_egress`、`test_cite_unknown_critical_not_enforced_at_transit` |
| 选项越界/对齐截断 | `test_options_area_beyond_frame_rejected`、`test_option_tlv_overrun_rejected`、`test_option_length_units_31_reserved_rejected`、`test_decoder_parses_rfc7179_tlv_layout` |
| 多播 RPF/树根失败 | `test_multicast_unauthorized_tree_root_rejected`、`test_multicast_rpf_failed_wrong_interface_rejected`、`test_multicast_rpf_failed_unknown_triple_rejected` |
| 邻接/外层 MAC/单播路径冒充 | `test_unauthenticated_source_mac_rejected`、`test_unknown_ingress_interface_rejected`、`test_unicast_dest_mac_mismatch_rejected`、`test_unicast_ingress_path_mismatch_rejected` |
| 跨租户 FGL/VLAN 越权 | `test_cross_tenant_fgl_unauthorized_rejected`、`test_cross_tenant_vlan_unauthorized_rejected`、`test_untagged_inner_denied_by_default`、`test_untagged_inner_accepted_when_policy_allows` |
| TRILL-in-TRILL 嵌套 | `test_trill_in_trill_after_vlan_rejected`、`test_trill_in_trill_after_fgl_rejected`、`test_inner_fgl_second_tag_wrong_tpid_rejected` |
| 表 API 与基础类型 | `test_policy_tables_direct_api`、`test_mac_address_value_semantics`、`test_error_strings_are_stable` |
