# IEC 62351-6:2020 GOOSE/SV 安全帧库（C++17）

本仓库提供可直接嵌入保护测控网关的零外部依赖 C++17 库，用于解析 IEC 61850 GOOSE/SV
以太网二层载荷中的 IEC 62351-6 扩展安全 SPDU，完成严格 BER 校验、HMAC-SHA256/AES-128-GMAC
完整性认证、算法防降级、GOOSE/SV 防重放、TTL 陈旧帧裁决、仿真帧授权和密钥轮换边界检查。

所有密码原语均在 `src/crypto.cpp` 内实现：

- SHA-256 与 HMAC-SHA256；
- AES-128 块加密、密钥扩展与列混合；
- GF(2^128) GHASH 与 AES-128-GMAC；
- 恒定时间标签比较和 80/128/256/64/128 位截断标签。

库只使用 C++17 标准库，不链接 OpenSSL、mbedTLS 或其他第三方密码库。

## 目录

- `include/iec62351_6/types.hpp`：线格式枚举、帧和策略类型、拒绝原因。
- `include/iec62351_6/ber.hpp` 与 `src/ber.cpp`：最短编码、边界安全的 BER 读写器。
- `include/iec62351_6/crypto.hpp` 与 `src/crypto.cpp`：SHA-256/HMAC/AES/GMAC。
- `include/iec62351_6/frame.hpp` 与 `src/frame.cpp`：帧解析、规范编码和 MAC 计算。
- `include/iec62351_6/guard.hpp` 与 `src/guard.cpp`：密钥注册表、策略和有状态网关。
- `tests/test_iec62351_6.cpp`：无第三方测试框架的完整单元测试。
- `examples/basic_usage.cpp`：GOOSE 签名、验证和重传示例。

## 线格式约定

库处理的是去掉以太网头和 EtherType 后的 IEC 61850 载荷，所有多字节整数均为大端序。

```text
偏移  长度  字段
0     2     APPID
2     2     Length
4     2     Reserved1：ExtendedPDU 完整 BER TLV 的字节数
6     2     Reserved2：bit15=SecurityInfo 标志，低 15 位=KeyVersion
8     N1    ExtendedPDU BER SEQUENCE（0x30）
8+N1  N2    原始 GOOSE/SV BER PDU
...   T     截断 MAC/GMAC 标签
```

本实现中的长度耦合关系为：

```text
Length = 8 + ExtendedPDU_TLV_total_length + Application_PDU_TLV_total_length
帧总长度 = Length + MAC_tag_length
Reserved1 = ExtendedPDU_TLV_total_length
```

`Length` 同时是 MAC 覆盖区长度：标签必须覆盖从 `APPID` 开始、到 GOOSE/SV 载荷末尾的连续字节流，
其中包含 8 字节固定头、`Reserved1`、`Reserved2` 和完整 ExtendedPDU。标签本身不参与 MAC。

### ExtendedPDU 字段

| BER tag | 字段 | 编码与范围 |
| --- | --- | --- |
| `0x80` | version | INTEGER，默认 1 |
| `0x81` | TimeOfCurrentKey | 32 位 UTC 秒 |
| `0x82` | TimeToNextKey | 16 位分钟偏移 |
| `0x83` / `0x0A` | SecurityAlgorithm | 枚举整数 |
| `0x84` | KeyID | 恰好 4 字节 OCTET STRING |
| `0x85` | InitializationVector | 恰好 12 字节 OCTET STRING |

算法线值与标签长度：

| 线值 | 算法 | 标签长度 |
| --- | --- | --- |
| `0` | `NONE` | 0 |
| `1` | `HMAC-SHA256-80` | 10 字节 |
| `2` | `HMAC-SHA256-128` | 16 字节 |
| `3` | `HMAC-SHA256-256` | 32 字节 |
| `4` | `AES-GMAC-64` | 8 字节 |
| `5` | `AES-GMAC-128` | 16 字节 |

### 应用载荷

GOOSE 使用外层 `[APPLICATION 1]` tag `0x61`，解析以下上下文字段：

- `0x80` `gocbRef`
- `0x81` `timeAllowedToLive`，单位毫秒
- `0x84` 8 字节 IEC 61850 时间戳，前 4 字节为 UTC 秒
- `0x85` `stNum`
- `0x86` `sqNum`
- `0x87` `simulation`（标准 GOOSE `test` 布尔量）
- `0x88` `confRev`

SV 使用外层 `[APPLICATION 0]` tag `0x60`：

- `0x80` `svID`
- `0x81` `smpCnt`
- `0x82` `confRev`

解析器强制 BER 长度最短编码、禁止不定长、所有 TLV 不得越界，并校验嵌套字段宽度和必填字段。

## 快速使用

```cpp
#include "iec62351_6.hpp"

using namespace iec62351_6;

KeyRegistry keys;
keys.addKey(0x01020304u, std::vector<uint8_t>(32, 0x11));

SecurityPolicy policy;
policy.required_algorithm = Algorithm::HmacSha256_256;
policy.key_grace_seconds = 30;

SecureFrameGateway gateway(policy, keys);

// frame 是网卡或上层协议栈交给网关的完整 IEC 61850 载荷。
const VerifyResult result = gateway.verify(frame, now_unix_ms);
if (!result.accepted) {
  // result.reason 为具体拒绝原因，result.message 为诊断信息。
}
```

构造测试或发送帧时可使用 `buildGooseFrame` / `buildSvFrame`。库会按线格式编码并自动计算标签：

```cpp
ExtendedSecurityInfo security;
security.time_of_current_key = 1'700'000'000u;
security.time_to_next_key_minutes = 60;
security.algorithm = Algorithm::HmacSha256_256;
security.key_id = {0x01, 0x02, 0x03, 0x04};

GooseFields goose;
goose.gocb_ref = "PROT/IED1/LLN0$GO$Trip";
goose.time_allowed_to_live_ms = 4000;
goose.event_time_seconds = 1'700'000'000u;
goose.st_num = 1;
goose.sq_num = 0;
goose.simulation = false;
goose.conf_rev = 1;

const std::vector<uint8_t> frame =
    buildGooseFrame(0x0001, 1, goose, security, key_secret);
```

`AES-GMAC-128` 的注册密钥必须恰好为 16 字节，IV 必须为 12 字节。

## 安全裁决顺序

`SecureFrameGateway::verify` 依次执行：

1. 固定头、BER 最短长度和边界解析；
2. `Length`、`Reserved1`、ExtendedPDU 实际消费长度三重耦合；
3. 算法策略和标签长度检查，拒绝 `NONE`、弱算法或截断标签降级；
4. `KeyID` 查找与密钥材料长度检查；
5. `TimeOfCurrentKey` / `TimeToNextKey` 和宽限期边界检查；
6. 恒定时间 MAC/GMAC 校验；
7. GOOSE `timeAllowedToLive` 陈旧帧检查；
8. `simulation=true` 授权检查；
9. GOOSE `stNum`/`sqNum` 或 SV `smpCnt` 防重放裁决；
10. 全部通过后才提交通道状态。

## 防重放与密钥轮换语义

- GOOSE 状态按 `(APPID, gocbRef)` 维护，并且不按 `KeyID` 拆分：
  - `stNum > last_stNum` 时，新帧 `sqNum` 必须为 `0`；
  - `stNum == last_stNum` 时，必须有 `sqNum > last_sqNum`；
  - `stNum` 回退、同状态 `sqNum` 重复或回退均拒绝。
- 新旧 `KeyID` 在轮换宽限期内可以分别认证，但共享同一 GOOSE 序号状态，不能用新 KeyID
  重置 `stNum/sqNum` 计数。
- 密钥区间按 `[TimeOfCurrentKey, TimeOfCurrentKey + TimeToNextKey * 60)` 计算；
  配置 `key_grace_seconds` 后，旧密钥在 `now_seconds < expiry + grace` 时仍可使用，
  到达宽限截止时刻立即作废。
- SV 状态按 `(APPID, svID)` 维护。默认周期模空间为 4000（`smpCnt` 0..3999），
  可通过 `setSvCycleModulus(..., 4800)` 切换到 4800（0..4799）。
  模距离为 0 判定重复；接近完整模空间的反向距离判定旧周期或乱序重放；
  `3999 -> 0` 和 `4799 -> 0` 作为合法回绕接受。
- 默认拒绝未授权 `simulation=true`。可通过 `SecurityPolicy::allow_simulation`
  全局允许，或调用 `authorizeSimulationChannel(APPID, gocbRef)` 按控制块授权。

网关内部使用互斥锁保护状态，可在单进程网关事件循环或多线程接收路径中使用。

## 构建与测试

使用 CMake：

```bash
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

也可以直接用 clang++ 编译测试和全部库源：

```bash
clang++ -std=c++17 -Wall -Wextra -Wpedantic -Werror -Iinclude \
  tests/test_iec62351_6.cpp \
  src/ber.cpp src/crypto.cpp src/frame.cpp src/types.cpp src/guard.cpp \
  -o iec62351_6_tests
./iec62351_6_tests
```

当前测试套件包含 261 项断言，覆盖：

- SHA-256、HMAC-SHA256、AES-128 和 AES-128-GMAC 标准/交叉向量；
- HMAC-SHA256-80/128/256 与 AES-GMAC-64/128 的正常 GOOSE/SV 认证；
- `NONE`、弱算法和截断标签降级拦截；
- APPID/头字段、ExtendedPDU、GOOSE/SV 字段和标签长度解析；
- BER 非最短长度、不定长、越界和 `Reserved1`/`Length` 耦合错误；
- MAC 头部、标签和载荷篡改；
- GOOSE `stNum` 回退、`sqNum` 重复、状态推进时 `sqNum` 未清零；
- TTL 边界和超时陈旧帧；
- `simulation=true` 默认阻断、通道授权和全局授权；
- SV 4000/4800 模空间、回绕、重复、旧周期和越界计数；
- 新旧 KeyID 共享序号状态、密钥未生效、宽限期边界和未知 KeyID。

## 范围说明

该库聚焦 IEC 62351-6 二层安全帧解析、密码校验和接收端裁决。以太网帧捕获、VLAN/EtherType
分流、密钥分发协议（如 GDOI）、密钥持久化和实际网卡时钟同步由网关宿主负责。库内的线格式
字段布局是对需求中指定 SPDU 结构的确定性 C++17 实现，并由自带编码器和测试固定。
