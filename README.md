# VPC 边缘隧道报文核验库

零外部依赖的 C++17 数据面报文核验库。库直接接收原始以太网帧，解析外层
IPv4/IPv6、UDP、Geneve（RFC 8926）或 VXLAN（RFC 7348），并在解封装后执行
VTEP 归属、VNI 租户隔离、内层源地址反欺骗与嵌套隧道拦截。

## 构建

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

库目标为 `vpc_gateway_verifier`，公开头文件为
`include/vpc_gateway/verifier.h`（也提供兼容入口
`include/vpc_gateway.h`）。构建使用 C++17，并对库和测试启用
`-Wall -Wextra -Wconversion -Werror`。

## 使用

```cpp
#include "vpc_gateway.h"

vpcgw::GatewayConfig config;
config.vtep_bindings.push_back({
    vpcgw::IpAddress::v4(10, 0, 0, 10),
    100,
});

vpcgw::TenantPolicy tenant;
tenant.vni = 100;
tenant.allowed_source_macs.push_back(
    vpcgw::MacAddress{{0x02, 0x00, 0x00, 0x00, 0x01, 0x01}});
tenant.allowed_source_prefixes.push_back({
    vpcgw::IpAddress::v4(10, 10, 0, 0),
    16,
});
config.tenants.push_back(tenant);

vpcgw::GatewayVerifier verifier(config);
const vpcgw::VerificationResult result =
    verifier.verify(packet_bytes.data(), packet_bytes.size());
if (!result.accepted()) {
    // result.error / result.error_offset 可用于数据面计数与审计。
}
```

`GatewayVerifier` 构造时保存配置副本，可在多线程间并发调用 `verify()`；
单次调用不分配除 `VerificationResult::geneve_options` 之外的动态内存。
`GeneveOptionView::value` 指向调用方传入的报文缓冲，缓冲生命周期必须覆盖
结果使用期。

## 校验策略

- 外层以太网支持零至两层 802.1Q/802.1ad 标签；IPv4 校验版本、IHL、
  Total Length、头校验和并拒绝所有分片；IPv6 校验负载长度、扩展头边界、
  最大 8 层扩展头，并拒绝分片与不可检查的 ESP。
- UDP 校验长度边界，并按目的端口区分 Geneve/VXLAN；端口白名单可配置。
- Geneve 校验 `Ver=0`、O/C 标志、全部保留位、VNI 保留字节和 16 位
  Protocol Type；选项按 Class/Type/C/R/Length 完整遍历，长度必须严格闭合。
  未知 Critical Option 默认拒绝；安全组 ID 与 MAC 认证标签重复时拒绝。
- VXLAN 要求 Flags 精确等于 `0x08`，两处保留字段必须为零。
- `(outer_src_ip, VNI)` 必须命中 `vtep_bindings`，且 VNI 必须有对应
  `TenantPolicy`。内层源 MAC 必须为单播并命中 MAC 白名单；内层源 IP 必须
  命中该 VNI 的 CIDR 白名单。
- 默认拒绝内层源/目的地址落入 `169.254.0.0/16`、`fe80::/10`、已配置的
  管理网段或任一 VTEP 地址。
- 默认拒绝内层 GRE、IP-in-IP、EtherIP、VXLAN 与 Geneve；除标准/配置端口
  外，还会识别任意 UDP 端口上具有合法 VXLAN/Geneve 头结构的载荷，防止
  改端口绕过。

## 可选策略

- `allow_geneve_oam`：默认 `false`，拒绝 OAM 载荷。
- `allow_geneve_native_ip`：默认 `false`。Geneve 直接携带 IPv4/IPv6 时没有
  内层源 MAC，因此默认 fail-closed；仅当上层已有其他认证机制时显式开启。
- `allow_nested_tunnels`：默认 `false`。
- `inspect_nested_header_signatures`：默认 `true`，对任意 UDP 端口执行嵌套
  隧道头结构识别。
- `block_inner_vtep_addresses`：默认 `true`，阻断内层报文访问宿主 Underlay。

## 测试

`tests/verifier_tests.cpp` 覆盖合规 Geneve/VXLAN 多选项报文、未知 Critical
Option、重复安全标签、Geneve/VXLAN 保留位走私、VTEP 与 VNI 错配、内层
MAC/IP 欺骗、IPv4 分片与校验和、IPv6 扩展头深度、Link-Local 访问以及
GRE/VXLAN/Geneve 嵌套隧道。
