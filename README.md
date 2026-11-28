# quic_gateway

可嵌入边缘安全网关/高防代理的 C++17 静态库，在解密 QUIC 载荷之前完成：

- QUIC v1（RFC 9000）与 QUIC v2（RFC 9369）Long/Short Header 线协议解析
- 单个 UDP 数据报内合并（Coalesced）分组解析
- RFC 9000 §16 变长整数解码与最小编码严格校验
- 客户端首包 Initial 的 1200 字节最小 UDP 数据报校验
- 按 `(src_ip, src_port, dcid)` 隔离的 3 倍字节预算反反射放大状态机
- HMAC-SHA256 无状态 Retry Token 签发/核验、TTL 与单次使用防重放
- Version Negotiation 随机未使用位生成与客户端降级攻击拦截

库不使用 OpenSSL、Boost 或其他第三方依赖，SHA-256 与 HMAC-SHA256 均在仓库内实现。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

库与测试统一启用：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

安装静态库与公开头文件：

```sh
cmake --install build --prefix /opt/quic_gateway
```

## 公开接口

- `include/quic_gateway/common.hpp`：`ByteView`、`ConnectionId`、`Endpoint`
- `include/quic_gateway/crypto.hpp`：`sha256`、`hmac_sha256`、常量时间比较
- `include/quic_gateway/quic.hpp`：变长整数、Long/Short Header、合并包解析
- `include/quic_gateway/anti_amplification.hpp`：3 倍放大预算状态机
- `include/quic_gateway/retry_token.hpp`：Retry Token 与防重放缓存
- `include/quic_gateway/version_negotiation.hpp`：Version Negotiation 生成/校验

### UDP 数据报解析

```cpp
#include "quic_gateway/quic.hpp"

quic_gateway::ParseOptions options;
options.from_client = true;
options.enforce_client_initial_datagram_size = true;
options.has_short_header_dcid_length = true;
options.short_header_dcid_length = 8;

quic_gateway::ParseResult result = quic_gateway::parse_udp_datagram(
    quic_gateway::ByteView(udp_payload.data(), udp_payload.size()), options);

if (!result.ok()) {
    // result.error / result.error_offset 可用于审计与丢弃决策
}
for (const auto& packet : result.packets) {
    // packet.type / dcid / scid / token / payload_offset / payload_length
}
```

解析规则：

- v1 类型位：`00 Initial`、`01 0-RTT`、`10 Handshake`、`11 Retry`
- v2 类型位：`00 Retry`、`01 Initial`、`10 0-RTT`、`11 Handshake`
- Long Header Fixed Bit 必须为 1；Version Negotiation 的 Fixed Bit 必须为 0
- DCID/SCID 最大 20 字节，任何截断、越界或非法长度均拒绝
- Initial 的 Token Length、Packet Length 使用严格边界检查
- 结构字段使用非最小变长整数编码时返回 `NonMinimalVarint`
- 客户端方向且首个分组为 Initial 时，UDP 数据报总长必须至少 1200 字节
- 解析服务端首包时，应将 `options.from_client` 设为 `false`
- Short Header 不携带版本与 DCID 长度；调用方必须通过上下文提供这两项信息

### 反反射放大

```cpp
quic_gateway::AntiAmplification budget;
const auto source = quic_gateway::Endpoint::ipv4(203, 0, 113, 7, 4433);
const auto dcid = *quic_gateway::ConnectionId::from_bytes(
    quic_gateway::ByteView(initial_dcid_bytes.data(),
                           initial_dcid_bytes.size()));

budget.record_received(source, dcid, valid_initial_datagram_size);
auto decision = budget.request_send(source, dcid, desired_response_size);
if (!decision.allowed) {
    // decision.remaining_bytes 是当前仍可发送的精确预算
}
```

未验证源地址的阶段严格满足 `tx_bytes <= 3 * rx_bytes`。超出预算的请求整体被阻断，不会部分记账。合法 Retry Token 核验成功或 Handshake 确认后可调用
`mark_source_verified()` 解除该限制。接收/发送计数使用饱和运算，不会发生 64 位回绕。

### Retry Token

```cpp
quic_gateway::RetryTokenPolicy policy;
policy.ttl_seconds = 30;
policy.max_future_skew_seconds = 5;
quic_gateway::RetryTokenCodec codec(secret_bytes, policy);
quic_gateway::RetryReplayCache replay_cache;

auto token = codec.issue(source, original_dcid, 0x00000001U, now_seconds);
auto verification = codec.verify(
    quic_gateway::ByteView(token.data(), token.size()),
    source, 0x00000001U, now_seconds, replay_cache);
if (verification.ok()) {
    // verification.metadata.original_dcid 用于关联 Retry 前的连接状态
}
```

Token 的 HMAC-SHA256 覆盖客户端 IP、端口、ODCID、签发时间戳、QUIC 版本和随机 nonce。核验依次检查格式、签名、源地址、版本、TTL、未来时间偏移，并且只在全部通过后写入防重放缓存。调用方应持久化 replay cache，并使用独立、足够长的服务端密钥。

### Version Negotiation

```cpp
auto vn = quic_gateway::make_version_negotiation(
    dcid, scid, {0x00000001U, 0x6b3343cfU});

auto check = quic_gateway::validate_client_version_negotiation(
    quic_gateway::ByteView(vn.data(), vn.size()),
    client_supported_versions, expected_dcid, expected_scid);
```

服务端生成时固定 Fixed Bit 为 0，并用随机字节填充 6 个未使用位。默认随机源为 `std::random_device`，测试可注入 `RandomByteSource`。客户端校验会拒绝包含自身任一当前支持版本的 Version Negotiation 响应，从而阻断伪造降级。

## 测试覆盖

`tests/` 包含独立、无第三方框架的单元测试，覆盖：

- SHA-256、HMAC-SHA256 官方向量与常量时间比较
- 1/2/4/8 字节变长整数、原始编码长度、非最小编码与截断
- QUIC v1/v2 四种 Long Header 类型位差异
- Initial Token/Length 边界、DCID/SCID 长度、Fixed Bit
- 客户端 Initial `< 1200` 拒绝与合规载荷通过
- Long/Long/Short 合并包解析
- 精确 3 倍预算、超预算整体阻断、Peer Key 隔离与 64 位溢出
- Retry Token 跨 IP/端口、版本、密钥、TTL、未来时间、篡改与重放
- 过期边界时刻的单次使用语义
- Version Negotiation 随机未使用位、CID 绑定、畸形包与降级响应拦截
