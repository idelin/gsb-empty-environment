# send-cga — 零依赖 SEND / CGA 校验库 (C++17)

面向双栈接入网关 IPv6 邻居发现协议栈的嵌入式校验库，按
[RFC 3971](https://www.rfc-editor.org/rfc/rfc3971) (SEcure Neighbor
Discovery, SEND) 与 [RFC 3972](https://www.rfc-editor.org/rfc/rfc3972)
(Cryptographically Generated Addresses, CGA) 实现：

- 解析 ICMPv6 邻居发现报文中的 CGA 选项 (类型 11)、RSA Signature 选项
  (类型 12)、Timestamp 选项 (类型 13) 与 Nonce 选项 (类型 14)；
- 按 RFC 3972 核验源地址 CGA：Collision Count ≤ 2、Subnet Prefix 一致、
  忽略 Sec/u/g 共 5 位后比对 Hash1 重建接口标识、Sec>0 时校验 Hash2 的
  `16×Sec` 个前导零，并执行策略 Sec 下限以拒绝降级；
- 按 RFC 3971 §5.3.4 实现 `TSlast`/`RDlast` 单调时间戳状态机与
  `Delta`/`Fuzz`/`Drift` 容差边界，拦截重放与时间戳回退；
- 提供一次性 Nonce 跟踪与请求/应答配对校验，拦截 Nonce 失配；
- 构造 RFC 3971 规定的规范化签名八元组，哈希与验签全部通过注入回调执行，
  库本身不含任何密码学实现，零外部依赖，仅需 C++17 标准库。

## 目录结构

```
include/send/send.hpp   公共 API (类型、解析、CGA 核验、状态机、校验器、编码工具)
src/send.cpp            库实现
tests/sha1.hpp          测试专用最小 SHA-1 (仅测试夹具使用，不属于库)
tests/test_send.cpp      单元测试 (自带极简断言框架，无第三方依赖)
CMakeLists.txt          CMake 构建静态库 send_cga + 测试 send_tests + CTest
Makefile                不依赖 CMake 的直接构建入口
```

## 构建与测试

CMake (推荐)：

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
```

或直接用编译器一步构建测试：

```sh
clang++ -std=c++17 -Wall -Wextra -Wpedantic -Iinclude -Itests \
    src/send.cpp tests/test_send.cpp -o send_tests
./send_tests

# 或： make test
```

测试当前为 **22 个用例 / 196 项断言全部通过**，并在
`-fsanitize=address,undefined` 下无报告。测试包含一个由 Node.js 独立
SHA-1 按 RFC 3972 生成的 Sec=1 固定预言向量
(`test_external_oracle_cga_vector`)。

## 快速上手

```cpp
#include "send/send.hpp"
using namespace send;

// 1) 注入密码学回调 (生产环境接 SHA-1/SHA-256 与 RSA/ECDSA 验签)。
CryptoCallbacks crypto;
crypto.hash = [](ByteView data) -> std::vector<uint8_t> {
    return my_sha1(data);  // 或 SHA-256 等敏捷哈希
};
crypto.verify_signature = [](ByteView publicKey, ByteView signature,
                             ByteView signedData) -> bool {
    return my_rsa_verify(publicKey, signature, signedData);
};
crypto.signature_length = [](ByteView publicKey) -> std::size_t {
    return rsa_signature_size(publicKey);  // 例如 RSA-2048 -> 256；可省略
};

SendPolicy policy;                 // 默认 RFC 常量 + 严格单调 TS 守卫
policy.cga.min_sec = 2;            // 网关策略：拒绝 Sec<2 的降级 CGA
SendValidator validator(std::move(crypto), policy);

VerifyInput in;
in.packet = ByteView(icmpv6_bytes, length);   // 从 ICMPv6 Type 字段开始
in.source = source_ipv6;                     // IPv6 源地址 (CGA)
in.destination = dest_ipv6;
in.arrival_ticks = now_in_ts_ticks();         // 见“时间刻度”
in.nonces = &nonce_tracker;                   // 可选：请求型 Nonce 状态

Verdict v = validator.verify(in);
if (!v.result.ok()) {
    // v.result.code 为精确错误码，例如 TimestampReplay / NonceMismatch /
    // MissingSignatureOption / SecDowngrade / Hash2ProofInvalid ...
    log_reject(v.result.code, v.result.detail);
}
```

只使用状态机或 CGA 核验也可以独立调用：

```cpp
TimestampReplayGuard guard(TimestampPolicy{});
auto check = guard.check(peerAddr, tsTicks, arrivalTicks);  // 纯检查
if (check.verdict == TimestampVerdict::KnownPeerAccepted)
    guard.commit(peerAddr, tsTicks, arrivalTicks);           // 全部校验通过后提交

Result r = verifyCgaAddress(sourceAddr, cgaOption, policy.cga, hashFn, &info);
```

## 协议实现要点

### 选项线格式

| 选项 | Type | 布局 (偏移均相对于选项首字节) |
| --- | --- | --- |
| CGA | 11 | `Type,Length(×8),PadLength,Reserved` + `Modifier[16]` + `SubnetPrefix[8]` + `CollisionCount[1]` + `PublicKey( DER TLV，按 DER 长度自界定切分 )` + `Extensions` + `Padding[PadLength]` |
| RSA Signature | 12 | `Type,Length,Reserved[2]` + `KeyHash[16]` (公钥哈希最左 128 bit) + `DigitalSignature` + 对齐填充 |
| Timestamp | 13 | `Type=13,Length=2,Reserved[2]` + `Timestamp[8]`；64 位值 = `(整秒 << 16) | 小数秒`，小数单位 1/65536 s |
| Nonce | 14 | `Type,Length` + `Nonce` (长度 = `Length*8 - 2`，含对齐字节) |

解析器按 `Length*8` 步进遍历选项，对截断、Length=0、越界、重复 SEND
选项给出精确错误；未知选项原样跳过以保持前向兼容。

### RFC 3972 CGA 核验流水线 (`verifyCgaAddress`)

1. `Collision Count ≤ policy.max_collision_count` 且 RFC 绝对范围 0/1/2；
2. CGA `Subnet Prefix` 与源地址高 64 位逐字节相等；
3. `Hash1 = H(CGA Parameters)` 取最左 64 位 (回调注入)；
4. 与源地址低 64 位接口标识比较，首字节忽略最高 3 位 `Sec` 与最低 2 位
   `u/g` (比较掩码 `0x1C`)，其余 7 字节必须全等；
5. `Sec = IID[0] >> 5`；`Sec < policy.cga.min_sec` 即 `SecDowngrade`；
6. `Sec>0` 时计算
   `Hash2 = H(Modifier ‖ 8 个零(替代 Subnet Prefix) ‖ CollisionCount ‖ PublicKey ‖ Extensions)`
   取最左 112 位，要求前导零位数 `≥ 16×Sec`。

### RFC 3971 规范化签名数据 (`buildSignedOctets`)

```
SEND_CGA_MESSAGE_TAG(16, 0x086FCA5E...7C08)
‖ Source IPv6(16) ‖ Destination IPv6(16)
‖ ICMPv6 Type(1) ‖ Code(1) ‖ Checksum(2，按报文中承载值)
‖ NDP 报文头 (ICMP Checksum 之后到选项区之前)
‖ RSA Signature 选项之前的全部 NDP 选项原始字节
```

签名选项本身及其后选项不纳入签名串，与 RFC “all NDP options preceding
... the RSA Signature option” 一致。校验器还会比对 RSA 选项 `Key Hash`
与 CGA 公钥哈希的最左 16 字节，确保签名选项绑定到同一把 CGA 公钥。

### 防重放状态机 (`TimestampReplayGuard`)

所有时间量统一使用 Timestamp 定点 tick (1 tick = 1/65536 秒，即线上
64 位 Timestamp 原始值)。`arrival_ticks` 由集成方把本地单调/墙上时钟
换算到同一刻度后传入 (例如 `ticks = ns * 65536 / 1e9`)。

- 新邻居 (无 `TSlast/RDlast`)：严格窗口 `-Delta < RDnew - TSnew < +Delta`，
  默认 `Delta = 300 s`；
- 已知邻居，按 RFC 3971 §5.3.4.2：
  - `RDnew < RDlast` → `ArrivalRollback`；
  - `TSnew <= TSlast` → `TimestampReplay` (库默认额外启用的严格单调守卫，
    可通过 `TimestampPolicy::strict_monotonic_ts=false` 退回 RFC 宽松语义；
    宽松模式下相等时间戳通过漂移检查但状态仅在 TS 前进时更新)；
  - 漂移/模糊不等式 (整数定点实现，Drift 默认 0.01 = 10000 ppm)：
    `TSnew + Fuzz > TSlast + (RDnew-RDlast)×(1-Drift) - Fuzz`，
    默认 `Fuzz = 1 s`；不成立 → `TimestampDrift`；
- 只有整条流水线 (CGA、Key Hash、签名、Nonce、时间戳) 全部通过后才
  `commit()` 更新 `TSlast/RDlast`，失败不污染邻居状态。

### Nonce 与报文类型

- `VerifyInput::expected_nonce`：直接指定本次请求期望的 Nonce，逐字节
  恒定时间比较；
- `NonceTracker`：网关为发出的 NS/RS 登记 `expect(peer, nonce)`，入站
  NA/RA 携带 Nonce 时按源地址匹配，成功后 `consume()` 用后即焚，失配不
  消费；
- 默认策略覆盖 NS(135)/NA(136)/RA(134)，可通过
  `SendPolicy::allowed_icmp_types` 调整；默认要求 CGA、RSA Signature、
  Timestamp 三选项存在 (可逐项关闭)；`enforce_option_order` 可选强制
  推荐次序 `CGA → Nonce → Timestamp → RSA Signature`。

## 攻击场景与测试映射

`tests/test_send.cpp` 覆盖的关键安全场景：

- **CGA 伪造**：篡改 Modifier/公钥 → `Hash1Mismatch`；错误 IID 哈希位 →
  `Hash1Mismatch`；前缀不符 → `PrefixMismatch`；Collision Count=3 →
  `CollisionCountTooHigh`；虚报 Sec=2/3 但 Hash2 零位不足 →
  `Hash2ProofInvalid`；受控哈希验证 32/48 零位边界；
- **Sec 降级**：真实 Sec=1 向量在 `min_sec=2` 下 → `SecDowngrade`；
  Sec=0 在 `min_sec=1` 下拒绝；外部 Node 预言向量同样验证；
- **时间戳回退/重放**：新邻居 Delta 边界 (含严格等号)、已知邻居
  `TSnew<TSlast` 与 `TSnew==TSlast` 重放、`RDnew<RDlast` 到达回退、
  漂移/Fuzz 等式边界、默认 1% Drift 下的停滞时间戳；
- **降级与剥离**：物理剥离 RSA Signature 选项 → `MissingSignatureOption`；
  不带签名的伪造 RA/NA → 拒绝；剥离 CGA → `MissingCgaOption`；
  篡改签名/被签名覆盖的 Timestamp/Key Hash → `SignatureInvalid` /
  `KeyHashMismatch`；验签回调恒假 → `SignatureInvalid`；
- **Nonce**：请求/应答匹配与一次性消费、失配拒绝且不提交状态、重放 NA
  因 Nonce 已消费被拒；
- **解析健壮性**：截断、Length=0、选项越界、未知选项跳过、重复选项、
  非 ND 类型、IPv6 文本解析；
- **端到端**：合法 RA 全流水线通过且校验器重建的签名串与签名方逐字节
  一致；NS/NA 请求型配对；同报文重放与时间戳前进序列；宽松/严格选项
  次序策略。

## 集成约定与边界

- 库不校验 IPv6 首部与 ICMPv6 校验和 (提供 `icmpv6Checksum()` 工具供
  集成方使用)；签名覆盖报文中承载的 Type/Code/Checksum，与 RFC 3971
  的规范化序列一致。SEND 发送侧按 RFC §5.2 先构造不含签名选项的报文、
  再追加签名选项；测试夹具 `buildMessage` 演示了两阶段构造。
- 回调应是无副作用或线程安全的；`VerifyInput::packet` 与所有解析视图
  的生命周期必须覆盖 `Verdict` 的使用期 (视图不拥有内存)。
- 密码学敏捷性：哈希回调可注入 SHA-1 (RFC 3971/3972 原生) 或
  SHA-256 等；签名回调可接 RSA-PKCS#1 v1.5 或其它算法；
  `signature_length` 用于从类型 12 选项中切出定长签名并校验对齐填充。
- 构建要求支持 C++17 的编译器 (已用 Apple Clang 21 / `-Wall -Wextra
  -Wpedantic` 与 ASan/UBSan 验证)，无第三方依赖。
