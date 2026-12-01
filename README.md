# vSwitch Guard — IPv6 NDP / DHCPv6 原始帧核验库

面向多租户虚拟交换机（vSwitch）数据面的**零外部依赖 C++17** 原始帧核验库。它直接解析
原始以太网 + IPv6 + 扩展头链 + ICMPv6/UDP 帧，在转发路径上执行严格的 **RA Guard
（RFC 6105 / RFC 7113）** 与 **DHCPv6 Shield（RFC 7610）** 策略，阻断利用 IPv6
Fragment Header、超深扩展头链藏匿 RA，以及伪造 RA/Redirect/RDNSS 与伪造 DHCPv6
服务器（Advertise/Reply/Reconfigure）的中间人劫持。

库只依赖 C++17 标准库，按
`-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译零警告；在 Apple clang 21 下
额外加 `-Wpedantic -Wshadow -Wsign-conversion` 亦全部通过。

## 需求与实现对照

| 任务要求 | 实现 | 覆盖测试 |
| --- | --- | --- |
| 严格解析以太网（单/双层 802.1Q，TPID `0x8100`/`0x88A8`） | `parse_frame` VLAN 循环，取最内层 VID 为有效 VLAN | 单 VLAN RA、QinQ 双层 RA |
| 40 字节 IPv6 固定头 + 全部标准扩展头（HBH `0`、Routing `43`、Fragment `44`、DestOpt `60`、AH `51`） | 按各自长度编码走链：`(Len+1)*8`、Fragment 固定 8B、AH `(Len+2)*4`；全部边界校验 | 五类扩展头链 + AH 非零 Length 编码 + 畸形扩展头 |
| RFC 7113 硬约束：拦截任意 Fragment Header（含原子分片 `Offset=0,M=0`） | `GuardPolicy::drop_fragment_headers`（默认开），检出即 `FRAGMENT_HEADER_PRESENT`，先于内容策略 | 原子分片藏匿 RA、第二分片（offset>0）、信任路由器口同样拦截 |
| 扩展头链深度超过策略上限 | `GuardPolicy::max_extension_headers`（默认 8），超限 `EXTENSION_CHAIN_TOO_DEEP` | 12 层 DestOpt 链拦截；2 层链放行；自定义上限 1 拦截 |
| 非路由器信任口无条件拦截 RA(134)/Redirect(137) | `PortTrust::RouterTrusted` 端口角色判断 | 主机口伪造 RA、主机口 Redirect、仅 DHCP 信任口收 RA |
| 授权路由器 RA 强制 HL=255 | `IcmpHopLimitInvalid` | HL=64 拦截 |
| 源地址必须为 `fe80::/10` 链路本地 | `is_link_local_ipv6`（首 10 bit `1111111010`） | 全局源、`fec0::/10` 站点本地源拦截 |
| ICMPv6 校验和正确 | 按 IPv6 伪首部（源/目/长度/NextHeader=58）+ 零校验和字段求反码和 | 正确校验和放行；篡改校验和拦截（RA 与 Redirect） |
| Prefix Information Option(Type 3) 严格落入 VLAN 授权前缀白名单 | `Prefix6::contains` 位前缀包含（允许等长或更具体），每个 PIO 都必须授权 | 合规 `/64` 放行、跨子网/过宽前缀/混合 PIO 拦截、`/48` 白名单包含 `/64` 放行 |
| 拦截伪造 RDNSS(Type 25) 恶意 DNS | 每个 RDNSS 地址必须在该 VLAN `authorized_rdnss` 内，空名单 fail-closed | 恶意 DNS、混合 DNS、无 DNS 白名单拦截；授权 DNS 放行 |
| DHCPv6 Shield：解析 UDP 546/547，拦截非授权口 Advertise(2)/Reply(7)/Reconfigure(10) | 仅 `547→546` 的服务器响应受管；端口需 `DhcpServerTrusted` | 三类服务器报文在主机口/仅路由器口拦截；授权服务器口放行 |
| Server Identifier Option(code 2) 与授权 DUID 精确匹配 | `VlanPolicy::authorized_server_duids` 逐字节比较 | DUID 匹配放行；DUID 不符、缺少 ServerID、VLAN 策略缺失、端口方向错误拦截；客户端 Solicit 放行 |
| 单元测试覆盖四个指定场景 | `tests/test_guard.cpp`，16 个用例 / 200 条断言，CTest 注册 | 全部 |

非 IPv6 ethertype（如 IPv4 `0x0800`）不在本库管辖范围，返回 `Permit/NotIpv6`，
避免影响交换机转发的其他协议流量；任何截断、长度字段越界、选项长度为 0 等畸形帧
一律 fail-closed 拒绝（`MalformedFrame` / `DhcpMessageMalformed`）。

## 目录结构

- `include/vswitch/guard/guard.hpp` — 公共 API、策略/报告/判决类型与常量。
- `src/guard.cpp` — 边界安全解析器、ICMPv6 校验和、前缀/DUID 匹配与策略引擎。
- `tests/frame_builder.hpp` — 测试与样例共用的原始线帧构造器（含正确校验和）。
- `tests/test_guard.cpp` — 零依赖迷你测试框架与全部单元测试。
- `tools/frame_check.cpp` — 命令行原始帧核验器（读取二进制帧文件 + 命令行策略）。
- `tools/sample_frames.cpp` — 生成一组攻击/合规样例帧到目录，供 CLI 端到端验证。
- `CMakeLists.txt` — 构建静态库 `vswitch_guard`、测试可执行文件、CLI 与样例生成器。

## 构建与测试

推荐使用 CMake + CTest：

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

也可以直接用任务指定的编译命令（零依赖，无需 CMake）：

```bash
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude -c src/guard.cpp -o guard.o
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude -Itests \
    tests/test_guard.cpp src/guard.cpp -o test_guard
./test_guard
```

在 macOS 沙箱中若 `/usr/bin/ar` 是失效的 xcode-select 桩，CMake 会自动改用
`/Library/Developer/CommandLineTools/usr/bin/ar`；也可显式传
`-DCMAKE_AR=.../ar -DCMAKE_RANLIB=.../ranlib`。

## 嵌入转发路径的用法

```cpp
#include "vswitch/guard/guard.hpp"

using namespace vswitch::guard;

GuardPolicy policy;
policy.max_extension_headers = 8;          // 扩展头深度上限
policy.drop_fragment_headers = true;        // RFC 7113：默认拒绝任何 Fragment Header

VlanPolicy vlan100;
vlan100.vlan_id = 100;
Prefix6 prefix;
parse_ipv6_address("2001:db8:100::", prefix.addr);
prefix.length = 64;
vlan100.ra_prefix_whitelist.push_back(prefix);
std::array<uint8_t, 16> dns{};
parse_ipv6_address("2001:db8:100::53", dns);
vlan100.authorized_rdnss.push_back(dns);
vlan100.authorized_server_duids.push_back(
    hex_decode("000100012a3b4c5d00112233"));
policy.vlans.push_back(vlan100);

// 每个入端口配置信任角色：HostUntrusted / RouterTrusted / DhcpServerTrusted（可按位或）
PortContext port{/*port_id=*/1, PortTrust::RouterTrusted};

// frame 指向收到的完整原始以太网帧，length 为字节数
Decision decision = inspect_frame(frame, length, port, policy);
if (!decision.allowed()) {
    // 丢弃并计数：decision.reason / reason_name(decision.reason) / decision.detail
    // decision.frame 含完整结构化解析结果（VLAN、扩展头、RA 选项、DHCPv6 选项等）
    drop_and_count(decision.reason);
}
```

`parse_frame(FrameView)` 可单独使用，返回 `FrameReport`（含每个扩展头偏移/长度、
Fragment 字段、RA 的 PIO/RDNSS、Redirect 地址与校验和结果、DHCPv6 选项列表），
便于交换机做镜像、日志或硬件卸载统计。

## 判决原因码

`Reason` 枚举（`reason_name()` 返回稳定字符串）覆盖：`Permitted`、`NotIpv6`、
`MalformedFrame`、`FragmentHeaderPresent`、`ExtensionChainTooDeep`、
`RaFromUntrustedPort`、`RedirectFromUntrustedPort`、`IcmpHopLimitInvalid`、
`IcmpSourceNotLinkLocal`、`IcmpChecksumInvalid`、`VlanPolicyMissing`、
`RaPrefixNotWhitelisted`、`RaRdnssNotAuthorized`、
`DhcpServerMessageFromUntrustedPort`、`DhcpServerIdMissing`、
`DhcpServerIdMismatch`、`DhcpMessageMalformed`、`DhcpPortDirectionInvalid`。

## 命令行核验器

```bash
cmake --build build --target vswitch_sample_frames
./build/vswitch_sample_frames samples          # 生成 ra_ok/ra_fragment/ra_deep/dhcp_* 等

./build/vswitch_guard_cli \
    --vlan 100 --prefix 2001:db8:100::/64 --dns 2001:db8:100::53 \
    --duid 000100012a3b4c5d00112233 --role router --verbose \
    samples/ra_ok.bin
# -> PERMIT PERMITTED ...

./build/vswitch_guard_cli --vlan 100 --prefix 2001:db8:100::/64 --role host \
    samples/ra_fragment.bin
# -> DENY FRAGMENT_HEADER_PRESENT ...
```

CLI 对每个文件打印 `PERMIT/DENY <REASON> - <detail>`；全部放行退出码 0，存在拒绝
退出码 1，用法/IO 错误退出码 2。

## 测试用例清单

1. 线协议常量与 RFC 编号一致；
2. 合规授权 RA（单 VLAN + 授权 RDNSS + 正确校验和）放行；
3. 合规 RA 经双层 802.1Q（QinQ `0x88A8` + `0x8100`）放行；
4. 合规授权 DHCPv6 Advertise 且 Server-ID DUID 精确匹配放行；
5. Fragment Header 藏匿 RA：原子分片（`offset=0,M=0`）与第二分片（`offset=1`）均拦截；
6. 非信任口伪造 RA 与 Redirect 拦截（含仅 DHCP 信任口）；授权路由器口合法 Redirect 放行；
7. RA Hop Limit≠255、全局源/`fec0::` 源拦截；
8. RA/Redirect 校验和错误拦截；
9. PIO 白名单：跨子网、过宽前缀、混合选项拦截；`/48` 包含 `/64` 放行；
10. 伪造/混合/缺省 RDNSS 拦截，授权 RDNSS 放行；
11. 12 层扩展头链拦截、2 层链（含校验和偏移）放行、自定义深度上限拦截；
12. 五类扩展头与 AH 长度编码解析；
13. DHCPv6 Shield：Advertise/Reply/Reconfigure 在主机口/仅路由器口拦截，
    DUID 不符/缺 ServerID/缺 VLAN 策略/端口方向错误拦截，客户端 Solicit 放行；
14. 畸形/截断帧（短以太网、IPv6 版本错误、RA 选项长度 0、扩展头越界、截断 IPv6、
    过短 RA）拒绝；
15. 非 IPv6 ethertype 透传；
16. IPv6/前缀/十六进制/原因码辅助函数。

## 参考标准

RFC 8200（IPv6 与扩展头）、RFC 4443（ICMPv6 与校验和）、RFC 4861（NDP/RA/Redirect）、
RFC 4862（SLAAC/PIO）、RFC 8106（RDNSS）、RFC 4302（AH）、RFC 6105（RA Guard）、
RFC 7113（RA Guard 绕过与分片/扩展头深度约束）、RFC 7610（DHCPv6 Shield）、
RFC 8415（DHCPv6 与选项）、IEEE 802.1Q（VLAN/QinQ TPID）。
