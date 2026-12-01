# OSPFv3 / RFC 7166 安全核验库

面向企业骨干网与数据中心路由控制面的零外部依赖 C++17 静态库。库直接接收
原始 IPv6 载荷，在 OSPFv3 报文进入协议状态机之前完成以下检查：

- 16 字节 OSPFv3 公共头严格解析：Version、Type、Packet Length、Router ID、
  Area ID、Checksum、Instance ID 和保留字节。
- RFC 7166 Authentication Trailer（AT）解析与 HMAC-SHA-256 验签。
- 可选 RFC 5613 LLS 块的边界检查，以及 L-bit / AT-bit 降级注入拦截。
- 按 `(Router ID, Instance ID, Packet Type)` 隔离的 64 位密码序列号窗口。
- Type 4 Link State Update 内 LSA 的边界、Fletcher-16、伪造自源和 MaxAge
  批量冲洗检查。
- 内置纯 C++17 SHA-256 与流式 HMAC-SHA-256，无 OpenSSL 或其他依赖。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

库与测试均使用 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译。

## 核心 API

公共头文件为 `include/ospfv3_security.hpp`。

```cpp
#include "ospfv3_security.hpp"

ospfv3::VerificationPolicy policy;
policy.local_router_id = 0x01020304U;
policy.require_known_adjacency = true;
policy.adjacent_router_ids.insert(0x0a0b0c0dU);
policy.security_associations[7U].key = {1, 2, 3, 4};
policy.max_max_age_lsas_per_update = 8U;

ospfv3::Ospfv3Verifier verifier(std::move(policy));
const ospfv3::Ipv6Address source = {
    0x20, 0x01, 0x0d, 0xb8, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
};

const ospfv3::VerificationResult result =
    verifier.verify(ipv6_payload, payload_length, source);
if (!result) {
    log_rejected_packet(
        result.status.code,
        ospfv3::error_code_name(result.status.code),
        result.status.detail);
}
```

`verify()` 只在全部检查通过后提交序列号；认证失败、结构异常或策略拒绝不会
推进重放窗口。`Ospfv3Verifier` 不是线程安全的，同一核验器实例应由单一接收
线程持有，或在外部加锁。

## RFC 7166 认证算法

认证尾长度固定为 48 字节：16 字节固定头（Auth Type、Auth Data Len、SA ID、
64 位序列号）加 32 字节 HMAC-SHA-256 摘要。`Auth Data Len` 包含完整 48 字节
AT，因此无 LLS 时 `Packet Length + Auth Data Len == total_len`。

摘要输入按 RFC 7166 4.5 节构造：

1. 复制完整 OSPFv3 报文、可选 LLS 块和 AT。
2. 将 OSPFv3 头部 Checksum 字段置零。
3. 将 AT 的 Authentication Data 字段填为 Apad。Apad 的前 16 字节为 IPv6
   源地址，其余 16 字节为 `0x878FE1F3` 重复四次。
4. 使用配置的 SA 密钥计算 HMAC-SHA-256，并以常量时间比较截获摘要。

序列号按大端 64 位读取，比较时包含高 32 位 BootCount 与低 32 位 SeqNo。相同
或更小的序列号一律视为重放。

## LSA 策略

Link State Update 中每个 LSA 都检查：

- `Length >= 20`、4 字节对齐且不越过 LSU 边界。
- `LS Age <= 3600`，并统计 MaxAge LSA 数量。
- 拒绝保留序列号 `0x80000000`。
- 按 RFC 2328 Appendix B 的 Fletcher-16 算法复算校验和。
- Router-LSA、Network-LSA、Intra-Area-Prefix-LSA 的载荷计数与变长前缀边界。
- 远端报文不得声明本机 Router ID 为 Advertising Router。

`max_lsas_per_update` 与 `max_max_age_lsas_per_update` 用于限制单包批量。
SA 记录可通过 `SecurityAssociation::expired` 标记下线；未配置的 SA ID 直接
返回 `UnknownSaId`。

## 测试覆盖

`tests/test_ospfv3_security.cpp` 覆盖：

- SHA-256 FIPS 向量与 HMAC-SHA-256 RFC 4231 向量。
- 合规 OSPFv3 LSU + RFC 7166 HMAC-SHA-256 验签。
- AT 缺失、AT-bit 与 L-bit 错配、LLS 长度异常。
- 摘要篡改、长度不一致、相同/回退 64 位序列号重放。
- 序列号窗口按 Instance ID 隔离、未知和过期 SA ID。
- Fletcher-16 篡改、非法 LSA 长度、保留 LSA 序列号。
- 伪造 Self-Originated MaxAge LSA 与异常 MaxAge 批量。

## 使用边界

本库仅解析 OSPFv3 明文载荷，不实现 IPv6 分片重组、IPsec、密钥协商或 SA
生命周期管理。调用方应完成分片重组，把实际 IPv6 源地址传给 `verify()`，并
在 SA 轮换或过期时更新 `VerificationPolicy`。一个认证密钥被多个邻居共享时，
仍应结合邻居源地址绑定、接口 ACL 和路由控制面的其他防护措施使用。
