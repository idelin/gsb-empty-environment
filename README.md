# MIKEY PSK 信令核验库

面向 VoIP/SRTP 网关的可嵌入 C++17 库，处理 RFC 3830 预共享密钥模式下的
`I_MESSAGE` / `V_MESSAGE`，完成严格线格式解析、KEMAC 认证与解密、密钥派生、
NTP-UTC/Counter 防重放和双程验证绑定。实现只依赖 C++17 标准库。

## 安全边界

- 公共头只接受 `version=1`、PSK 的 `I_MESSAGE(0)` / `V_MESSAGE(1)` 和 SRTP
  `CS ID map type=0`。
- `Next Payload` 按单链表逐段解析。首段类型必须与公共头一致，后续段类型必须与
  前一段 `next` 一致；载荷长度不得越过消息尾部，链末尾不得有残留字节。
- `T` 仅接受 64 位 NTP-UTC 或 32 位 COUNTER；`RAND` 至少 16 字节；`ID` 长度、
  SP TLV 长度和 KEMAC 内部长度均做无符号边界检查。
- KEMAC 在解析阶段即拒绝 `Encr alg=0` 和 `Mac alg=0`。验签路径仅接受
  AES-CM-128 与 HMAC-SHA-256-256，MAC 固定 32 字节，不做截断接受。
- 验证器强制派生密钥长度为 `encr=16`、`auth=32`、`salt=14` 字节，避免宿主
  误配置成弱密钥。
- 先对“公共头至 KEMAC MAC 字段之前”的完整字节区间做常量时间 MAC 比较，只有
  验签成功后才调用 AES-CTR 解密 Key Data。
- 内层 Key Data 必须完整覆盖解密明文。支持 Key Data Type `0..3`，KV 支持
  `0=NULL`、`1=4 字节 SPI`、`2=两个 32 位秒级时间边界`；密钥材料长度必须在
  `16..max_key_data_bytes` 内。
- SP 必须存在且协议类型匹配宿主配置；若 SP 声明 SRTP 加密算法，则必须与 KEMAC
  一致，并默认拒绝 SP 中的 NULL 加密/认证算法。宿主可注入额外策略校验回调。
- 重放缓存按 `(InitiatorID, CSB ID)` 隔离。同一会话时间戳严格递增；NTP-UTC 还
  必须位于允许时钟偏差窗内。缓存满时只清理已过保留期的 NTP 会话，不会为了接纳
  新会话而淘汰活跃会话。
- `V_MESSAGE` 必须携带与原始 I 消息相同的 `CSB ID`、时间戳类型/值、PRF、#CS、
  CS ID map 类型、发起方身份和可选响应方身份。验证通过后 pending 状态立即消费，
  同一 V 消息不能重放。

## 线格式子集

公共头为 10 字节固定部分加 SRTP CS ID 映射表：

```text
version(8) | data_type(8) | next_payload(8) | V(1) || PRF(7)
CSB ID(32) | #CS(8) | CS ID map type(8) | SSRC(32) * #CS
```

普通载荷头为 `next(8) | type(8) | payload_length(16)`，长度包含 4 字节载荷头。
支持的类型值：

```text
KEMAC=1  T=5  ID=6  V=9  SP=10  RAND=11
```

SP 载荷体为 `policy_no(8) | protocol_type(8) | param_len(16) | TLV...`。KEMAC
载荷体为：

```text
Encr alg(8) | Encr data len(16) | Encr data | Mac alg(8) | Mac len(16) | MAC
```

KEMAC 解密后的 Key Data 子载荷为 `Type(4) || KV(4) | Key data len(16) | data`。

## 密钥派生

`derive_kemac_keys` 支持两种兼容模式：

- `Rfc3830Constants`：使用 RFC 3830 表 4.1 的预共享/信封密钥常量
  `encr=0x150533E1`、`auth=0x2D22AC75`、`salt=0x29B88916`，输入为
  `constant(32) | CSB ID(32) | RAND`。
- `NamedLabels`：使用 `encr_key` / `auth_key` / `salt_key` ASCII 标签，输入为
  `label | 0x00 | CSB ID(32) | RAND`。
- `Rfc3830TgkConstants`：兼容从 TGK 派生业务密钥时使用的
  `0x15798CEF` / `0x1B5C7973` / `0x39A2C14B`。

三种模式均由调用方提供的 `HMAC-SHA256` 回调计算，默认强度相同。验证器默认使用
`Auto`：依次尝试上述三种模式，最终仍必须通过 KEMAC MAC。
`Rfc3830Constants` 模式的 KEMAC AES-CM IV 为
`[S XOR (0x0000 || CSB ID || Timestamp)] || 0x0000`；`NamedLabels` 兼容模式
则使用 14 字节盐值后接 16 位零计数器。

库自带经测试向量验证的 HMAC-SHA256 / AES-128-CTR 参考实现，也允许宿主替换为硬件
加速或受审计的密码回调：

```cpp
mikey::VerifierConfig config;
config.psk = psk;                          // 预共享主密钥
config.crypto.hmac_sha256 = my_hmac_sha256;
config.crypto.aes_ctr = my_aes_ctr;
config.unix_time_seconds = [] { return now_unix_seconds(); };
config.clock_skew = std::chrono::seconds(120);
```

## 使用

```cpp
#include "mikey/mikey.hpp"

auto verifier = mikey::SessionVerifier::create(std::move(config));
if (!verifier) {
    // verifier.status.code / detail
}

auto initiator = verifier->accept_initiator(i_message);
if (!initiator) {
    // 所有错误均为 fail-closed；不会返回未认证的 Key Data
}

for (const auto& key : initiator->key_data) {
    // key.key 为解密后的 TGK/TEK；key.kv / SPI / 有效期已核验
}

auto responder = verifier->accept_verification(v_message);
```

`SessionVerifier` 内部加锁，可由多个信令线程共享。回调在锁内同步执行，应避免
阻塞。若使用 `V_MESSAGE`，I 消息公共头的 `V` 位必须置位；否则验证器不会保存
pending 状态。

## V 消息 MAC

主校验格式为：

```text
HMAC-SHA256(auth_key,
    V_MESSAGE[0 .. Ver data offset)
    || InitiatorID
    || ResponderID
    || Timestamp value)
```

其中 `Timestamp value` 对 NTP-UTC 为 64 位大端原值，对 COUNTER 为 32 位大端原值。
为兼容已有实现，验证器也接受“完整原始 I_MESSAGE”和“V 前缀 + 完整原始 I_MESSAGE”
两种 HMAC 输入；所有输入都使用同一派生 `auth_key`，且 V 头部 `CSB ID` 与时间戳
仍需与 I 消息完全一致，不会放宽跨会话绑定。

`verification_mac_input(...)` 可生成主校验格式的待签名缓冲区。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

自动化测试覆盖：

- 合法 PSK 双程 I/V 协商、KEMAC 解密和 V MAC；
- `Encr alg=NULL` / `Mac alg=NULL` 降级拦截；
- Next Payload 链越界截断、首段不匹配、KEMAC 非末尾；
- NTP 时钟窗、严格递增防重放、Counter 模式；
- KEMAC/SP/V MAC 篡改、跨会话 V 消息嫁接、SP 与 KEMAC 算法不一致；
- SHA-256、HMAC-SHA256 与 AES-128-CTR 标准测试向量。
