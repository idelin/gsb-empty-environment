# SRv6 / uSID 数据面核心库（C++17，零外部依赖）

面向路由器数据面的可嵌入 C++17 库：直接处理原始网络字节序 IPv6 报文，解析
`Hop-by-Hop` / `Routing Type 4 (SRH)` / `Destination Options` 扩展头链，执行
RFC 8754 + RFC 8986 的 SRv6 端点行为与 RFC 9800 NEXT-CSID（`uN`）压缩转发。

库不依赖操作系统、DPDK、Boost 或任何第三方组件，只使用 C++17 标准库；所有源文件
在 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 下零告警。

## 功能概览

- 严格解析 IPv6 首部、扩展头链、SRH 的 `Hdr Ext Len` / `Segments Left` /
  `Last Entry` / `Tag` 与可选 TLV（`Pad1`、`PadN`、`HMAC`）。
- 拒绝 `Segments Left > Last Entry`、段列表越界、TLV 越界、HMAC 未按 `8n`
  对齐以及截断报文。
- 二进制 Radix Trie 最长前缀匹配（LPM）SID 表，查找深度不超过 128 bit。
- 端点行为：`End`、`End.X`、`End.DT4`、`End.DT6`、`uN`，均支持
  `PSP`（Penultimate Segment Pop）与 `USP`（Ultimate Segment Pop）变体。
- 头端行为：`H.Encaps` 与 `H.Encaps.Red`。Reduced 模式把首跳只写入外层
  Destination Address，SRH 中不再重复该 SID。
- `PSP` / `USP` / `End.DT*` 精确维护外层 `Payload Length` 与前驱扩展头的
  `Next Header`；解封装时维护内层 IPv4 头校验和。
- `Hop Limit` 递减归零返回 ICMPv6 Time Exceeded 描述，并可生成完整
  ICMPv6 Type 3 / Code 0 报文。
- 对每个截断长度与随机字节变异都不会越界读取（测试中已用 ASan/UBSan 验证）。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

库目标为 `srv6_core`（静态库）；测试目标为 `srv6_tests`。CMake 已为库和测试
统一打开 `-Wall -Wextra -Wconversion -Werror`。

## 目录结构

```
include/srv6/
  address.hpp        IPv6 / IPv4 地址解析、格式化、前缀匹配
  prefix_table.hpp   固定宽度地址的二进制 Radix Trie LPM
  bytes.hpp          网络字节序读写工具
  packet.hpp         Packet、扩展头 / SRH 视图、严格解析、SRH 剥离与解封装
  sid.hpp            Behavior、SID 表、VRF / FIB
  router.hpp         Router 数据面、Outcome
  builder.hpp        SRH / IPv6 报文构造
  icmp.hpp           ICMPv6 Time Exceeded 构造与校验和验证
  srv6.hpp           汇总头文件
src/                 对应实现
tests/               56 个验收与边界测试
```

## 快速开始

```cpp
#include "srv6/srv6.hpp"

using namespace srv6;

Ipv6Address addr(const char* text) {
    Ipv6Address value;
    Ipv6Address::parse(text, value);
    return value;
}

int main() {
    Packet packet = Packet::fromBytes(raw_bytes, raw_length);
    Packet original = packet;  // 需要生成 ICMP 时保留调用前报文

    Router node;
    node.sidTable().add(
        addr("2001:db8:1::1"), 128,
        Behavior::endX(addr("fe80::2"), /*interface=*/3, /*psp=*/true));

    const Outcome outcome = node.process(packet);
    if (outcome.forwarded()) {
        // outcome.next_hop / outcome.out_interface 交给链路层
    } else if (outcome.time_exceeded) {
        Packet icmp = Packet(buildIcmpv6TimeExceeded(
            original, addr("2001:db8:1::1"), addr("2001:db8:1::2")));
    }
}
```

## 解析与校验

```cpp
ParseResult parsed = parse(packet);  // 默认严格模式
if (!parsed.ok) {
    // parsed.error / parsed.error_offset / parsed.detail
}
```

`ParsedPacket` 提供：

- `packet_length = 40 + Payload Length`（排除链路层填充）。
- `ext_headers[]`：每个扩展头的类型、偏移、长度、`Next Header` 以及
  “哪个字节保存着指向本头的 Next Header”。
- `has_srh` / `srh`：SRH 偏移、总长、`Segments Left`、`Last Entry`、`Tag`、
  段列表偏移、TLV 区偏移。
- `tlvs[]`：每个 TLV 的类型、长度、绝对偏移与对齐结果。
- `upper_layer_offset` / `upper_layer_protocol`：所有扩展头之后的有效载荷位置。

严格校验包括：

- IPv6 版本必须为 6；`40 + Payload Length` 不得超过实际捕获字节。
- 扩展头长度必须至少 8 字节、按 8 字节步进且不得越界；支持 `Hop-by-Hop`、
  `Routing`、`Fragment`、`AH`、`Destination Options`、`Mobility`、`HIP`、
  `Shim6`。
- Routing Type 4：`8 + 16 * (Last Entry + 1) <= (Hdr Ext Len + 1) * 8`，
  否则视为段列表被 `Hdr Ext Len` 截断。
- `Segments Left > Last Entry` 严格模式直接拒绝。
- TLV：`Pad1` 必须只占 1 字节；`PadN`/其他 TLV 的 Type+Length+Value 必须完全
  落在 TLV 区内；`HMAC`（Type 5）按 RFC 8754 要求相对 SRH 起点满足 `8n` 对齐。
- 非 4 的 Routing Type 在 `Segments Left != 0` 时拒绝（无法安全跳过）。

### H.Encaps.Red 的 `Segments Left` 例外

Reduced 封装把路径首跳 `S1` 只放在外层 DA，SRH 中仅保存 `Sn ... S2`，因此
`Segments Left = n - 1`、`Last Entry = n - 2`，即合法的 `SL == Last Entry + 1`。

- 直接调用 `parse(packet)` 的严格模式仍会拒绝任何 `SL > Last Entry`。
- 数据面使用 `SrhValidationMode::AllowReducedFirstHop`，只额外接受
  `SL == Last Entry + 1` 这一种 reduced 首跳形态；`SL > Last Entry + 1` 仍拒绝。

```cpp
ParseOptions options;
options.srh_mode = SrhValidationMode::AllowReducedFirstHop;
ParseResult parsed = parse(packet, options);
```

## SID 表与行为

SID 表按最长前缀匹配返回 `SidEntry { Behavior, prefix_len }`：

```cpp
node.sidTable().add(addr("2001:db8:1::1"), 128, Behavior::end());
node.sidTable().add(addr("2001:db8:2::"),  48,  Behavior::uN(48));
```

| `BehaviorKind` | 工厂函数 | 说明 |
| --- | --- | --- |
| `End` | `Behavior::end()` | `SL > 0`：`SL--`，`DA = SegmentList[SL]`，`HL--`，按新 DA 转发；`SL == 0`：本地交付 |
| `End.X` | `Behavior::endX(nexthop, ifid)` | 与 `End` 相同，但转发到配置的邻接而非查 FIB |
| `End.DT4` | `Behavior::endDt4(vrf)` | `SL == 0` 时剥离外层，内层 IPv4 目的查 VRF，TTL-- 后转发 |
| `End.DT6` | `Behavior::endDt6(vrf)` | 同上，内层 IPv6 目的查 VRF，HL-- 后转发 |
| `uN` | `Behavior::uN(locator_bits)` | 16 位微段左移 / 跨容器 SRH 续接 |
| `H.Encaps` | `Behavior::hEncaps(path)` | 完整 SRH 封装 |
| `H.Encaps.Red` | `Behavior::hEncapsRed(path)` | 首跳只写外层 DA 的精简封装 |

所有端点行为可通过 `withPsp()` / `withUsp()` 或工厂参数打开 POP 变体。

### End / End.X 与 PSP / USP

- 普通 `End` / `End.X`：`SL > 0` 时先 `SL--`，再把 `SegmentList[SL]` 写回
  IPv6 DA，`Hop Limit--`，然后转发。
- `PSP`：仅当 `SL == 1`（倒数第二跳）时，先把 `SL` 置 0、`DA` 写为
  `SegmentList[0]`，随后删除整个 SRH，重写前驱头的 `Next Header` 为 SRH 的
  `Next Header`，`Payload Length -= SRH 总长`，再转发。
- `USP`：仅在 `SL == 0` 时删除 SRH 并把报文交给 SRH 的下一层协议。

### End.DT4 / End.DT6

要求 `SL == 0`。行为删除外层 IPv6 首部及全部扩展头，保留内层原始报文；然后：

- `End.DT4`：检查内层版本为 4，读取内层目的地址，查 `vrfTable().getOrCreate(vrf).ipv4`；
  命中后内层 TTL--、重算 IPv4 头校验和并转发。
- `End.DT6`：检查内层版本为 6，读取内层目的地址，查对应 `ipv6` FIB；
  命中后内层 Hop Limit-- 并转发。
- 无 VRF / 无路由返回 `Outcome::Kind::Drop` 且 `error == NoRoute`。

### H.Encaps / H.Encaps.Red

输入内层 IPv4 或 IPv6 原始报文，输出外层 IPv6（可选 SRH）+ 内层报文。

设策略路径为 `S1, S2, ..., Sn`：

| 模式 | 外层 DA | SRH 段列表（线序） | `Segments Left` | `Last Entry` | SRH 长度 |
| --- | --- | --- | --- | --- | --- |
| `H.Encaps` | `S1` | `Sn ... S1` | `n-1` | `n-1` | `8 + 16n` |
| `H.Encaps.Red`（`n >= 2`） | `S1` | `Sn ... S2` | `n-1` | `n-2` | `8 + 16(n-1)` |
| `H.Encaps.Red`（`n == 1`） | `S1` | 无 SRH | — | — | `0` |

外层 `Payload Length = SRH 长度 + 内层报文长度`；外层 `Next Header` 在压入 SRH
时为 43，否则为 4（内层 IPv4）或 41（内层 IPv6）。

```cpp
Behavior policy = Behavior::hEncapsRed({S1, S2, S3});
policy.outer_source = headend_address;
policy.hop_limit = 64;
policy.traffic_class = 0x2e;
policy.flow_label = 0x12345;
policy.tag = 0xabcd;

Outcome outcome = headend_router.encapsulate(inner_packet, policy);
```

### uN（NEXT-CSID / Shift-and-Forward）

库把 128 位 uSID 容器建模为：

```
[ Locator Block: locator_bits 位 ][ 16 位微段 #0 ][ 16 位微段 #1 ] ... [ 0 填充 ]
```

`locator_bits` 必须使剩余位数是 16 的整数倍。处理一个 `uN` SID 时：

1. 读取微段 #1（即紧跟在当前 SID 后的“下一微段”）。
2. 若微段 #1 非零：把 `[locator_bits, 128)` 区间整体左移 16 位，最低 16 位补零；
   **不修改 SRH，也不修改 `Segments Left`**。
3. 若微段 #1 为零：说明当前容器耗尽；若 `SL > 0`，执行 `SL--` 并把
   `SegmentList[SL]` 作为下一 128 位容器写入 DA（不额外移位），否则
   返回 `NoNextSegment`。
4. 递减 `Hop Limit`，按新 DA 查 FIB 转发。

`uN` 的 `PSP` 变体在容器边界且 `SL == 1` 时加载最后一个容器后剥离 SRH；
`USP` 变体在 `SL == 0` 且容器耗尽时剥离 SRH 并本地交付。

## Hop Limit 与 ICMPv6

所有需要转发的行为在转发前递减 `Hop Limit`。若收到 `Hop Limit <= 1` 的报文：

- `Outcome::kind == Drop`
- `Outcome::time_exceeded == true`
- `Outcome::icmp_version == 6`、`icmp_type == 3`、`icmp_code == 0`
- `Outcome::error == HopLimitExpired`

可以据此生成标准 ICMPv6 Time Exceeded：

```cpp
Bytes icmp = buildIcmpv6TimeExceeded(
    original_packet, router_address, original_source, /*max_quote=*/1232);
bool checksum_ok = verifyIcmpv6Checksum(Packet(icmp));
```

内层 IPv4 TTL 归零时返回 `icmp_version == 4`、`icmp_type == 11`、`icmp_code == 0`。

## 关键 API 速查

```cpp
// 解析 / 重写
ParseResult parse(const Packet&, const ParseOptions& = {});
bool stripSrh(Packet&, const ParsedPacket&);
bool decapsulateOuter(Packet&, const ParsedPacket&);
Ipv6Address readSegment(const Packet&, const SrhView&, std::uint8_t index);

// 构造
Bytes buildSrh(const SrhSpec&);
Bytes buildIpv6Packet(nh, hop_limit, src, dst, payload);
Bytes buildIcmpv6TimeExceeded(...);

// 转发
Outcome Router::process(Packet&);
Outcome Router::encapsulate(Packet&, const Behavior&);

// 表
bool SidTable::add(prefix, prefix_len, Behavior);
PrefixTable<N, T>::insert(prefix, prefix_len, value);
const T* PrefixTable<N, T>::lookup(address);
VrfTable::getOrCreate(vrf_id);            // .ipv4 / .ipv6
```

`Router::setDirectForwarding(bool)` 默认打开：全局 FIB 无匹配时把新 DA 当作直连
下一跳，便于单机仿真。需要严格“无路由即丢弃”时关闭它。VRF 查询永不使用该回退。

## 验收测试映射

| 验收点 | 测试 |
| --- | --- |
| `H.Encaps.Red` 精简 SRH 构造 | `h_encaps_red_omits_first_sid_from_srh`、`h_encaps_red_two_segments_end_to_end`、`h_encaps_red_single_segment_omits_srh` |
| Reduced 多跳端到端 | `h_encaps_red_multi_hop_end_to_end` |
| `PSP` 倒数第二跳剥离并改写前驱 `Next Header` | `endx_psp_strips_srh_at_penultimate_hop`、`psp_rewrites_ipv6_next_header_when_srh_is_first`、`un_psp_pops_srh_at_container_boundary` |
| `PSP` 后再 `End.DT4` 的完整链路 | `h_encaps_red_psp_then_dt4_end_to_end` |
| `uN` 容器内连续左移、SRH 不动 | `un_shift_within_container_does_not_touch_srh` |
| `uN` 归零后无缝衔接下一容器 | `un_switches_container_when_carrier_exhausted`、`un_container_sequence_is_seamless`、`un_full_container_list_switch` |
| `uN` 与更具体 `End.DT4` SID 的 LPM 组合 | `un_final_micro_segment_dispatches_to_more_specific_dt4` |
| `SL > Last Entry` 畸形包拦截 | `parse_reduced_srh_strict_rejects`、`parse_rejects_segments_left_beyond_reduced_slot`、`engine_rejects_malformed_segments_left` |
| `End.DT4` 解封装与 VRF 转发 | `end_dt4_decapsulates_and_forwards_in_vrf`、`end_dt4_without_vrf_route_drops`、`end_dt4_inner_ttl_expiry` |
| 截断 / TLV / 对齐 / 变异健壮性 | `parse_rejects_truncated_payload`、`parse_rejects_short_hdr_ext_len_for_last_entry`、`parse_srh_tlvs_and_alignment`、`parser_survives_every_truncation`、`parser_survives_byte_mutations` |

## 限制与说明

- 仅解释 Routing Type 4；其他 Routing Type 在 `SL == 0` 时作为普通扩展头跳过，
  在 `SL != 0` 时拒绝。
- 不实现 IPsec AH/ESP 校验、分片重组、IPv6 Jumbogram、SRH HMAC 计算；HMAC TLV
  仅做长度边界、跳过与对齐校验。
- `H.Encaps.Red` 在路径只有 1 个 SID 时省略 SRH，因此不携带 `Tag`；需要
  `Tag` 时请使用完整 `H.Encaps`。
- `uN` 的零微段编码假设微段在地址中左对齐、尾部补零；若最后一段耗尽且没有
  后续容器，返回 `NoNextSegment`，需要本地交付时请配置 `USP` 或为非 `uN`
  的最终 SID。
- 库只负责 IPv6 数据面语义与字节重写；链路层下一跳、邻接解析、路由协议与
  控制面 SID 注册由调用方负责。
