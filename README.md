# SCION EPIC Path Authentication

可嵌入 C++17 转发面路径认证库。零第三方依赖，仅使用标准库，内含
AES-128、RFC 4493 AES-CMAC 与 CBC-MAC 实现。适用于 SCION 边界路由器、
软件数据面或测试探针。

## 功能

- 解析 SCION 通用首部、地址首部、PathMeta、多个 InfoField 与最多 64 个
  12 字节 HopField。
- 解析标准 SCION 路径类型和 EPIC-HP 路径类型。EPIC-HP 扩展包含
  `PktID`、`PHVF` 与 `LHVF`。
- 按 `SegID ^= MAC[:2]` 逐跳累加，校验当前 AS 的 16 字节 AES-CMAC 输入块
  与 6 字节截断 MAC。
- 默认 AES-128-CMAC；若某 AS 通过控制面约定使用 CBC-MAC，可设置
  `RouterConfig::hop_mac_algorithm = HopMacAlgorithm::Aes128CbcMac`。
- 校验所有路径时间戳、每个 HopField 的 `Timestamp + (1 + ExpTime) *
  86400/256` 过期时间、EPIC 时间戳新鲜度。
- 校验 EPIC 前末跳 PHVF 和目的端 LHVF。
- 线程安全、容量受限、按时间清理的 `(源 SCION 地址, PktID)` 重放过滤器；
  MAC 与 EPIC 全部通过后才原子提交。
- 提供当前跳转发校验和持有全部逐跳密钥时的完整路径链校验。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

若系统 `xcode-select` 未配置，可显式指定编译器：

```sh
cmake -S . -B build \
  -DCMAKE_CXX_COMPILER=/Library/Developer/CommandLineTools/usr/bin/clang++
```

测试覆盖 AES 与 RFC 4493 CMAC 向量、三段合法路径逐跳放行、全路径链校验，
以及路径段拼接、HopField 换序、MAC/EPIC 因子篡改、过期/未来路径、错误入口
接口和重放拦截。

## 快速使用

```cpp
#include "scion_epic/scion_epic.hpp"

auto parsed = scion_epic::parse_scion_packet(
    scion_epic::ByteSpan(packet_data, packet_size));
if (!parsed) {
    // parsed.error().code, parsed.error().message
}

scion_epic::RouterConfig config;
config.forwarding_key = local_as_forwarding_key;
config.has_forwarding_key = true;
config.expected_ingress_interface = authorized_ingress_if;
config.now_unix = static_cast<std::uint32_t>(time(nullptr));
config.epic_hop_key = penultimate_hop_epic_key;       // EPIC-HP 前末跳
config.epic_destination_key = destination_epic_key;   // EPIC-HP 末跳

scion_epic::ReplayFilter replay_filter;
auto result = scion_epic::validate_at_router(
    parsed.value(), config, &replay_filter);
if (!result) {
    // 失败关闭：丢弃数据包，不得继续转发
}
```

`expected_ingress_interface == 0` 表示不启用接口 ACL；非零时必须与数据包中
按 C 标志换算后的实际入口接口一致。`reject_zero_interface` 默认拒绝保留值
接口 0。

持有整条路径所有 HopField 密钥时，可校验完整链：

```cpp
auto chain = scion_epic::verify_path_chain(
    packet, per_hop_keys, now_unix, true /* 检查 ExpTime */);
```

`per_hop_keys` 按 HopField 全局顺序提供。链校验先从当前 `InfoField.SegID`
反推出段首累加值，再重放每个 HopField 的 MAC，因而能同时发现段内换序、
删除、拼接以及跨段状态不一致。

边界路由器验证成功后，用下面接口完成本跳的 SegID 累加并推进
`CurrHF/CurrINF`。返回值 `true` 表示还有下一跳，`false` 表示本包已到路径
末端：

```cpp
auto next = scion_epic::advance_to_next_hop(parsed.value());
if (!next) {
    // 不得转发
}
```

## 线格式

字节偏移均从零开始，多字节整数为大端。

**SCION 通用首部（12 字节）**

| 偏移 | 大小 | 字段 |
| --- | --- | --- |
| 0 | 4 | Version(4) / TrafficClass(8) / FlowID(20) |
| 4 | 1 | NextHdr |
| 5 | 1 | HdrLen（4 字节为单位） |
| 6 | 2 | PayloadLen |
| 8 | 1 | PathType（SCION=1，EPIC-HP=3） |
| 9 | 1 | DT(2) / DL(2) / ST(2) / SL(2) |
| 10 | 2 | RSV |

**地址首部**

`DstISD(2) || DstAS(6) || SrcISD(2) || SrcAS(6) || DstHostAddr || SrcHostAddr`。
地址长度为 4、8、12 或 16 字节，由 DL/SL 编码。

**EPIC-HP 扩展（16 字节，位于 PathMeta 之前）**

`EpicTS(4) || Counter(4) || PHVF(4) || LHVF(4)`。
`PktID = EpicTS || Counter`。

**PathMeta（4 字节）**

`CurrINF(2) || CurrHF(6) || Seg0Len(8) || Seg1Len(8) || Seg2Len(8)`。
`CurrHF` 是全局 HopField 下标，`CurrINF` 是当前 InfoField 下标。

**InfoField（8 字节）**

`RSV(6) || P || C || RSV(8) || SegID(16) || Timestamp(32)`。

**HopField（12 字节）**

`RSV(6) || I || E || ExpTime(8) || ConsIngress(16) || ConsEgress(16) ||
MAC(48)`。

`C=1` 时实际入口/出口为 `ConsIngress/ConsEgress`；`C=0` 时二者交换。

## HopField MAC

设当前 PathMeta 指向 HopField `HF_i`，线上 `SegID` 已由此前各跳累加。16 字节
MAC 输入块为：

```text
00 00 || SegID(2) || Timestamp(4) || 00 || ExpTime(1)
      || ConsIngress(2) || ConsEgress(2) || 00 00
```

计算：

```text
sigma_i = AES-128-CMAC(K_AS, input_block)[0:6]
SegID_next = SegID XOR sigma_i[0] XOR sigma_i[1]
```

当前 AS 只需本 AS 转发密钥即可验证当前跳。此时 `SegID` 已绑定此前 MAC 链；
修改任一前序 MAC、交换 HopField、伪造入口接口或改变 ExpTime 都会使当前 MAC
失配。完整链校验需要全部逐跳密钥，并重建每段段首 SegID。

CBC-MAC 变体对同一个 16 字节输入块使用零 IV AES-CBC-MAC，截断规则一致；默认
配置始终使用 AES-CMAC。

## EPIC-HP 因子

规范化输入：

```text
Flags(1) || Timestamp(4) || PktID(8) || Origin || PayloadLen(2)
Origin = SrcISD(2) || SrcAS(8, 低 48 位有效) || SrcHostAddr(SL 字节)
```

```text
PHVF = AES-128-CMAC(K_ph, input)[0:4]   // 前末跳
LHVF = AES-128-CMAC(K_lh, input)[0:4]   // 末跳
```

`K_ph`/`K_lh` 是相应跳的 16 字节 EPIC 认证器/扩展密钥。前末跳验证 PHVF，
目的 AS 验证 LHVF。`Flags` 和 `Timestamp` 取自第一个 InfoField。

EPIC 包时间按 `Timestamp[s] * 1e6 + (1 + EpicTS) * 21us` 还原；默认最多允许
2 秒包寿命和 1 秒时钟偏差，可在 `RouterConfig` 调整。

## 安全语义

- **密码学失败关闭**：任何长度、范围、MAC、EPIC、时间或重放错误都返回错误，
  调用方不得继续转发。
- **重放提交顺序**：只有当前跳 MAC 和适用的 PHVF/LHVF 全部成功后才写入
  重放过滤器；被篡改包不会污染过滤器状态。
- **常量时间 MAC 比较**：Hop MAC、PHVF、LHVF 均使用常量时间比较。
- **重放键**：`SrcISD || SrcAS || SrcHostAddr || PktID`，过滤器为每 AS 实例
  独立状态，容量与保留时间可配置。
- **解析边界**：严格检查 `HdrLen`、地址长度、段长度、当前下标和路径总长度；
  不读取或解释上层负载内容。

库是路径认证组件，不替代 SCION 控制面路径构造策略、DRKey 密钥派生或路由表。
调用方必须只向路由器注入本 AS 转发密钥及获授权的 EPIC 扩展密钥。

## 参考

- SCION Header Specification: <https://docs.scion.org/en/latest/protocols/scion-header.html>
- SCION Data Plane IETF Draft: <https://www.ietf.org/archive/id/draft-dekater-scion-dataplane-15.html>
- RFC 4493, The AES-CMAC Algorithm: <https://www.rfc-editor.org/rfc/rfc4493>
