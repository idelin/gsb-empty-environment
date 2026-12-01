# mpgre — MPLS-over-GRE 原始报文核验库（C++17）

面向多租户骨干边缘节点（PE 路由器）：在解封装 MPLS-over-GRE 流量、进入租户 VRF
**之前**，对原始字节流做可嵌入转发平面的严格核验。纯 C++17、无任何第三方依赖，
全部解析先做边界检查；以
`-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译零告警（已对全部 12 个翻译
单元逐一验证），并通过 50 个单元测试与 AddressSanitizer/UBSan 全套运行。

## 阻断的威胁

- **跨 VRF 标签注入**：`(外层源 IPv4, GRE Key)` 必须命中隧道授权表并绑定到 VRF；
  MPLS 底部 VPN 标签必须注册在该 VRF 名下；内层源 IP 必须属于该 VRF 的合法前缀。
  伪造外层源 IP 复用他租户 Key、夹带他租户 VPN 标签均被拒绝。
- **特殊保留标签 DoS**：标签 `0..15`（含 `Label 1` Router Alert、`Label 13`
  GACH/GAL 等 RFC 3032 保留值）默认在任意栈位置拒绝；`TTL == 0` 一律拒绝。
- **隐蔽嵌套隧道逃逸**：GRE `Protocol Type` 必须为 `0x8847`（MPLS 单播）；
  解封装后的内层 IPv4/IPv6 若携带 GRE(47)、MPLS-in-IP(137)、IP-in-IP(4)、
  IPv6-in-IP(41)，包括藏在 IPv6 扩展头链之后，一律拒绝；内层长度必须闭合、
  分片报文拒绝。
- **解析越界 / 栈不终止**：标签栈深度上限默认 8（含第 8 层边界），必须遇到
  `Bottom-of-Stack S=1`；任何长度不足都返回明确错误码，不存在越界读。
- **GRE 完整性与重放**：`C=1` 时按 RFC 1071 校验覆盖 GRE 头（校验字段置零计算）
  及全部载荷；`S=1` 时按流维护 64 位滑动防重放窗口（正确处理 32 位序号回绕），
  且仅在整包所有检查通过后才提交窗口状态，避免畸形包推动高水位造成 DoS。

## 报文管线与规则

输入是**从外层 IPv4 头开始的原始 L3 字节流**（不含以太网/链路层头），缓冲区长度
必须与外层 IPv4 `Total Length` 闭合。

| 阶段 | 规则 | 失败错误码（`include/mpgre/error.hpp`） |
| --- | --- | --- |
| 外层 IPv4 | version=4；IHL≥5 且不越界；Total Length 与缓冲区闭合；protocol=47；无 MF/片偏移；可选 RFC1071 头校验和 | `OuterIp*` |
| GRE 固定头 | 见下方位布局；Version=0；Reserved0 9 位 `0x0FF8` 全零；旧 R 位 `0x4000` 与所有未知位同样拒绝；Protocol=`0x8847` | `GreVersionMismatch` / `GreReservedBitsSet` / `GreProtocolUnsupported` / `GreTruncated` |
| GRE 选项 | `C=1`：校验和 + Reserved1（Reserved1 必须为 0）；`K=1`：32 位 Key；`S=1`：32 位 Sequence；顺序 C 字(4B)→Key(4B)→Seq(4B)，逐字段边界检查 | `GreReserved1NonZero` / `GreTruncated` |
| GRE 校验和 | `C=1`：对 `[GRE 头起点, 外层 IP 总长终点)` 做 RFC1071 复核（含校验字段整体折叠应为 `0xFFFF`），覆盖全部载荷 | `GreChecksumBad` |
| 隧道授权 | `K=1`：精确查找 `(outer_src_ip, gre_key)` → `TunnelBinding{vrf, trusted}`；默认策略强制要求 K | `TunnelNotAuthorized` / `GreKeyMissing` |
| MPLS 栈 | 每 4B：Label=`word>>12 & 0xFFFFF`、TC=`(word>>9)&7`、S=`(word>>8)&1`、TTL=`word&0xFF`；深度 ≤ `maxLabelDepth`（默认 8）；必须 S=1 收尾；TTL≠0；保留标签策略；注册 VPN 标签的租户归属校验；底部标签必须已注册且归属隧道 VRF | `Mpls*` |
| 内层 IP | 版本 4/6；长度闭合（v4 Total==剩余；v6 `40+PayloadLength==剩余`）；拒绝分片；协议/IPv6 扩展链不含隧道协议；源地址 ∈ 标签/隧道对应 VRF 的 CIDR | `Inner*` |
| 防重放 | `S=1`：按 `(outer_src, outer_dst, key)` 的滑动窗口判定 | `ReplayDuplicate` / `ReplayOutsideWindow` |

GRE 16 位标志字（网络序 `loadBe16`）布局：

```
 wire bit:  0     1      2      3   4 ............ 12   13..15
            C     R(旧)  K      S   Reserved0 (9位)      Version (=0)
 value mask:0x8000 0x4000 0x2000 0x1000  0x0FF8           0x0007
```

## 目录结构

```
include/mpgre/        公共头：mpgre.hpp 伞头 + error/protocol/byteio/checksum/
                      prefix/replay/authority/verifier
src/                  库实现（静态库目标 mpgre）
tests/                零依赖测试框架、报文构造器与 50 个用例（mpgre_tests）
examples/mpgre_check.cpp  命令行核验工具；examples/tunnel.conf 示例授权配置
scripts/make_sample.cpp   开发用样例报文生成器（复用 tests 构造器）
CMakeLists.txt        CMake/CTest 构建（含 macOS ar 垫片兜底）
Makefile              题目给定严格标志的直接构建入口
```

## 构建与测试

```bash
# 方式一：Makefile（库与测试均使用 -std=c++17 -Wall -Wextra -Wconversion -Werror）
make test        # 编译并运行 50 个单元测试
make all         # 额外构建 build-make/mpgre_check 命令行工具
make clean

# 方式二：CMake + CTest
cmake -S . -B build-cmake
cmake --build build-cmake -j
ctest --test-dir build-cmake --output-on-failure

# 逐翻译单元的题面原始标志核验（零告警）
for f in src/*.cpp tests/*.cpp examples/mpgre_check.cpp; do
  clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude -c "$f" -o /tmp/x.o
done

# 内存/未定义行为动态验证（产物放在 $TMPDIR）
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror -g -O1 \
  -fsanitize=address,undefined -fno-omit-frame-pointer -Iinclude \
  src/*.cpp tests/main.cpp tests/test_*.cpp -o "$TMPDIR/mpgre_tests_asan"
"$TMPDIR/mpgre_tests_asan"
```

> 本机 `/usr/bin/ar` 可能是未配置开发者目录的 xcode 垫片；CMakeLists 与 Makefile
> 会在存在时改用 `/Library/Developer/CommandLineTools/usr/bin/ar`，Linux 不受影响。

## 库用法

```cpp
#include "mpgre/mpgre.hpp"

mpgre::Authority auth;                       // 配置期授权表（只读共享）
auth.addTenant(100, "tenant-a");
auth.addVpnLabel(100, 1001);                 // VRF 100 分配的 VPN 标签
auth.addSourcePrefixV4(100, "10.0.0.0/24"); // 该租户合法内层源前缀
auth.addSourcePrefixV6(100, "2001:db8::/64");
auth.addTunnel(0xC6336401u /*198.51.100.1*/, 0x11223344u /*GRE Key*/,
               100 /*VRF*/, false /*untrusted peer*/);

mpgre::Policy policy;                        // 默认即加固策略，可逐项放宽
mpgre::Verifier verifier(auth, policy);      // 内部带每流防重放状态（线程安全）

mpgre::VerificationResult r = verifier.verify(packet.data(), packet.size());
if (!r.ok()) {
    // r.error 为稳定错误码；mpgre::errorString(r.error) 为可读原因；
    // r.message 含具体数值；r.packet 保留已解析字段便于日志/审计。
    reject(mpgre::errorString(r.error), r.message);
} else {
    // r.packet.labels / greKey / greSequence / matchedVrf / innerSource ...
}
```

线程模型：`Authority` 在配置完成后只读，可被多个 `Verifier` 共享；单个
`Verifier::verify` 可被多线程并发调用（重放窗口表由内部互斥保护）。重放状态可用
`verifier.resetReplay()` 清空（测试/切换场景用）。

## 命令行工具

```bash
./build-make/mpgre_check --config examples/tunnel.conf sample.raw
./build-make/mpgre_check sample.raw          # 无配置：仅结构核验
# 退出码：0=ACCEPT，2=REJECT，1=用法/IO/配置错误
```

配置行：`tenant <vrf> [名称]`、`label <vrf> <label>`、`prefix4|prefix6 <vrf> <CIDR>`、
`tunnel <外层源IP> <Key(支持0x)> <vrf> [trusted]`、`max-depth <n>`；`#` 起始为注释。

## 测试覆盖与题目要求映射

50 个用例全部位于 `tests/test_*.cpp`，使用自带的零依赖注册式框架
（`tests/test_framework.hpp`）与确定性报文构造器（`tests/packet_builder.hpp`，
合法报文的长度/校验和均按 RFC 真实计算）。题目点名的五个场景：

| 要求场景 | 对应用例 |
| --- | --- |
| 合规 MPLS-over-GRE 校验 | `gre_compliant_mpls_over_gre_verified`、`gre_key_only_tunnel_without_c_and_s_ok`、`inner_ipv6_compliant_prefix_accepted`、`mpls_eight_label_stack_with_bottom_accepted` |
| GRE 保留位非零拦截 | `gre_reserved0_nine_bits_nonzero_rejected`（9 位 `0x0FF8`）、`gre_legacy_routing_bit_rejected`（旧 R 位）、`gre_version_one_rejected`、`gre_reserved1_nonzero_rejected` |
| GRE 校验和错误拦截 | `gre_checksum_field_corruption_rejected`、`gre_checksum_covers_entire_payload`（翻转载荷字节后失配） |
| 缺失 `S=1` 越界拒绝 | `mpls_missing_bottom_of_stack_rejected`、`mpls_truncated_label_word_rejected`、`mpls_stack_beyond_max_depth_rejected`、`mpls_nine_label_stack_rejected_even_with_bottom`；全套在 ASan 下无越界 |
| 注入 Router Alert(Label 1) 拦截 | `mpls_router_alert_label_one_rejected`；另覆盖 `mpls_gach_label_thirteen_rejected`、`mpls_reserved_label_buried_as_outer_rejected` |
| 跨 VRF 标签越权阻断 | `mpls_cross_vrf_vpn_label_blocked`、`mpls_spoofed_outer_source_or_key_blocked`（伪造外层源 IP / 错误 Key）、`mpls_bottom_label_not_allocated_blocked`、`inner_ipv4_source_prefix_outside_tenant_rejected` |

其余覆盖：外层 IPv4 校验和/分片/协议/长度闭合/截断（`test_gre.cpp`）、TTL=0、
可配置深度、可信对等体策略放宽（`test_mpls.cpp`）、内层 IPv4/IPv6 长度闭合、
四种嵌套隧道协议、IPv6 扩展头链藏匿 GRE、内层分片与版本错误（`test_inner.cpp`）、
CIDR 解析与匹配（含 IPv6 压缩/IPv4-mapped）、授权表配置校验、重放窗口重复/迟到/
窗外/32 位回绕、端到端重放拒绝与复位、无 Key 可选路径（`test_auth_replay.cpp`）。

## 设计边界

- 库本身不做内存分配之外的系统调用；不依赖 socket/平台 API，地址解析与校验和均为
  纯 C++ 实现，便于移植到转发平面或编译器环境。
- 所有多字节读取经 `loadBe16/loadBe32` 且调用前完成长度判定；标签/GRE/内层循环均有
  剩余字节与深度双重上限。
- 错误码是稳定的 ABI 级枚举（只追加），`VerificationResult` 同时携带可读消息与
  部分解析结果，方便数据面日志与计数。
