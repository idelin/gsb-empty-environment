# EIGRP 控制面安全组件（C++17，零第三方依赖）

面向自治系统内部网关路由器的可嵌入 EIGRP（IP 协议号 88）控制面安全库，依据
[RFC 7868](https://www.rfc-editor.org/rfc/rfc7868) 实现：

- 20 字节 EIGRP 固定头与 Type/Length/Value TLV 序列的严格解析；
- RFC 1071 IP 反码校验和（覆盖整个 EIGRP 报文）；
- 内置 SHA-256（FIPS 180-4）与 HMAC-SHA-256（RFC 2104），常量时间摘要比对；
- Type `0x0002` Authentication TLV 的编解码与 HMAC-SHA256 签验；
- 强制 SHA-256 认证模式：拒绝无认证 TLV 与 MD5（Auth Type 2）降级；
- 密钥链 Key ID 匹配、accept 时间窗与多密钥轮换；
- 按 `(源地址, AS Number, Virtual Router ID)` 维护的邻接防撕裂状态机
  （Pending → Up → Down），含 Sequence/Ack/CR 推进规则与重放拦截；
- K1–K6 与 AS/VRID 精确一致性校验及明确拒绝原因；
- 完备自包含单元测试（32 个用例 / 226 项检查）与端到端攻击推演 demo。

仅使用 C++17 标准库，macOS 下 Apple Clang 21 / CMake 4 可直接构建通过。

## 目录结构

```
include/eigrpsec/
  sha256.hpp        # SHA-256 + HMAC-SHA256 + 常量时间比较 + hex
  checksum.hpp      # RFC 1071 反码校验和
  address.hpp       # 源地址抽象（IPv4 4 字节 / IPv6 16 字节，含文本解析）
  packet.hpp        # EIGRP 固定头、TLV、严格解析器与报文构造
  auth_tlv.hpp      # Authentication TLV(0x0002) 编解码、签名输入规范化
  authenticator.hpp # 强制 SHA-256 策略、验签、签名构造器
  keychain.hpp      # 密钥与 accept/send 时间窗、Key ID 查找
  kvalues.hpp       # Parameters TLV(0x0001)：K1–K6、Hold Time、Goodbye 标记
  neighbor.hpp      # 邻接上下文与防撕裂状态机 AdjacencyGuard
  result.hpp        # 稳定拒绝原因码与诊断文案
  eigrpsec.hpp      # 总览头文件
src/                # 上述组件的实现（编译为静态库 eigrpsec）
tests/              # 自包含测试框架与 5 个测试翻译单元
examples/attack_demo.cpp  # 脚本化攻击场景演示（同时注册为 ctest）
scripts/build_and_test.sh # 不依赖 CMake/ar 的直接 clang++ 构建+测试脚本
CMakeLists.txt      # 构建静态库、eigrp_tests、eigrp_demo 并注册 ctest
```

## 快速开始

### 方式一：CMake（推荐）

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure

# 也可以直接运行测试二进制与演示
./build/eigrp_tests
./build/eigrp_demo
```

本仓库的 `CMakeLists.txt` 在 macOS 上会自动优先使用
`/Library/Developer/CommandLineTools/usr/bin/ar`，规避 `/usr/bin/ar`
xcode-select 垫片在无活动开发者目录时的归档失败；Linux 等平台使用默认工具链。

### 方式二：直接用编译器（无需 CMake）

```bash
bash scripts/build_and_test.sh
# 产物：build-direct/eigrp_tests、build-direct/eigrp_demo
```

或手动编译：

```bash
clang++ -std=c++17 -O2 -Wall -Wextra -Iinclude \
  tests/main.cpp tests/test_crypto.cpp tests/test_wire.cpp \
  tests/test_auth.cpp tests/test_adjacency.cpp \
  src/*.cpp -o eigrp_tests
./eigrp_tests

clang++ -std=c++17 -O2 -Iinclude examples/attack_demo.cpp src/*.cpp -o eigrp_demo
./eigrp_demo
```

## 线协议实现要点

### 20 字节固定头（大端）

| 偏移 | 长度 | 字段 | 约束 |
| --- | --- | --- | --- |
| 0 | 1 | Version | 必须为 `2` |
| 1 | 1 | Opcode | `1 Update / 2 Request / 3 Query / 4 Reply / 5 Hello / 6 SIA-Query / 7 SIA-Reply` |
| 2 | 2 | Checksum | 整个 EIGRP 报文的 RFC 1071 反码校验和（校验时字段归零） |
| 4 | 4 | Flags | bit0 `Init`(0x1)、bit1 `CR`(0x2)、bit2 `RS`(0x4)、bit3 `EOT`(0x8) |
| 8 | 4 | Sequence | 发送方序列号 |
| 12 | 4 | Ack | 对端已确认序列号 |
| 16 | 2 | Virtual Router ID | 邻接身份三元组之一 |
| 18 | 2 | Autonomous System Number | 邻接身份三元组与 HMAC 绑定域 |

### TLV 序列与解析红线

- 每个 TLV 为 `Type(u16 BE) | Length(u16 BE，含 4 字节头) | Value(Length-4)`；
- `Length >= 4`，且 `Offset + Length <= 报文长度`（严禁越界/嵌套越界）；
- TLV 走查必须精确对齐报文末尾，残留 1–3 字节按截断拒收；
- 同一报文出现多个 Authentication TLV（`0x0002`）直接以
  `DUPLICATE_AUTH_TLV` 拒绝；
- Authentication TLV 内部字段长度与 Key Size/摘要长度不一致时按
  `AUTH_TLV_MALFORMED` 拒绝。

### Authentication TLV（Type 0x0002）

组件采用与 Cisco HMAC-SHA-256 抓包一致的线格式（SHA-256 时整 TLV 56 字节）：

```
Type             u16 = 0x0002
Length           u16 = 56（SHA-256）/ 40（本组件编码的 MD5 降级样本）
Auth Type        u16 = 3（SHA-256）；2 = 传统 MD5（强制模式下拒绝）
Key Size         u16 = 32（摘要长度）
Key ID           u32（本地密钥链匹配）
Key Sequence     u32（HMAC 覆盖的认证序列元数据）
Reserved/Nullpad u8[8]，编码为 0
Digest           u8[Key Size]（SHA-256 为 32 字节 HMAC）
```

### HMAC-SHA256 签名输入（严格按任务约束）

签名/验签双方共用 `buildSigningInput()`，规范化输入为：

```
canonical_packet = 完整 EIGRP 报文，其中：
  1) 头部 Checksum 字段（偏移 2..3）清零；
  2) Authentication TLV 内 Digest 区清零；
binding_domain   = 调用方传入的源 IP 地址原始字节
                   （IPv4 4 字节 / IPv6 16 字节）
                 + Autonomous System Number（u16 大端）
HMAC             = HMAC-SHA256(key_secret, canonical_packet || binding_domain)
```

签名流程：先以零校验和、零摘要组装报文 → 计算 HMAC → 写入摘要 → 最后计算并
回填 RFC 1071 校验和。验签时先校验报文校验和，再按相同规范化重算 HMAC，
并用 `constantTimeEqual()` 逐字节常量时间比对。源地址/AS 任一被篡改都会导致
`BAD_DIGEST`，因此“拿真实邻居签名的报文改源地址重放”必然失败。

### 认证策略与密钥链

- `AdjacencyGuard` 默认 `AuthMode::RequireSha256`：
  - 无 Authentication TLV → `MISSING_AUTHENTICATION`；
  - Auth Type = 2（MD5）→ `AUTH_DOWNGRADE_MD5`（防降级，先于摘要校验拒绝）；
  - 其他未知类型 → `UNSUPPORTED_AUTH_TYPE`；
  - Key ID 无匹配 → `UNKNOWN_KEY_ID`；
  - 密钥存在但当前时间不在 `[acceptFromMs, acceptUntilMs)` →
    `KEY_OUTSIDE_VALIDITY_WINDOW`；
  - 摘要不符 → `BAD_DIGEST`。
- `KeyChain` 支持多密钥与重叠时间窗，模拟 Key ID 轮换（见
  `tests/test_auth.cpp` 的 `multi_key_rotation_time_windows` 与
  `tests/test_adjacency.cpp` 的 `multi_key_rotation_through_state_machine`）。

## 邻接防撕裂状态机

身份键 `NeighborKey = (IpAddress 源地址, ASN, VRID)`，`AdjacencyGuard` 为每个
身份维护 `NeighborContext`（状态、Hold 截止时间、序列号高水位、拒绝原因等）。

处理管线（`AdjacencyGuard::handlePacket`）按顺序执行，任一环节失败即记录
拒绝原因并返回，**不触碰**状态与 Hold Timer：

1. 结构解析 + 整报文校验和；
2. 强制 HMAC-SHA256 认证（含防降级、密钥窗、常量时间比对、源/AS 绑定）；
3. ASN / VRID 与本地配置精确一致；
4. 读取 Parameters TLV（Type `0x0001`）的 K1–K6 与 Hold Time；
5. K1–K6 与本地 `GuardConfig.localK` 逐项一致（不一致给出 `K_VALUE_MISMATCH`
   及具体 K 下标与双方值）；
6. Sequence/Ack/CR 推进规则；
7. 提交状态机并刷新 Hold Timer。

状态转移与防撕裂规则：

- `Pending` 收到**认证通过且 K/AS/VRID 匹配的 Hello（含 Parameters）** → `Up`，
  以 `now + HoldTime*1000` 设置 Hold 截止时间；
- 任何认证通过的报文都会刷新 Hold Timer；未认证/被拒报文绝不刷新；
- Cisco 优雅关闭 Goodbye 的线协议特征是 Hello 的 **K1–K6 全部为 `0xFF`**
  （不可能的运营配置；旧版本实现会误判为 K 值不匹配）。该标记在 K 比对之前
  识别；对 `Up` 邻居且控制序列号前进的认证 Goodbye → `Down`；
- 带 `Init` 标志的 Update 与 Goodbye Hello 属于状态变更触发报文，其头部
  Sequence 必须严格大于该邻居身份的 `triggerSequenceHigh` 高水位；
  相等/更旧一律判 `STALE_SEQUENCE`（过期重放），且不执行拆除、不刷新定时器。
  高水位跨 Down/Up 周期保留，防止旧 Goodbye/Init 在新邻接上重放致震荡；
- 带 `CR` 标志的报文维护独立 `crSequenceHigh`，回退重放判
  `STALE_CR_SEQUENCE`；
- 入向 Ack 若超过本机经 `noteOutgoingSequence()` 记录的已发可靠序列号高水位，
  判 `INVALID_ACK`；
- `expireHoldTimers(nowMs)` 扫描超时的 `Up` 邻居 → `Down`（`HOLD_TIMER_EXPIRED`）；
- `Down` 后收到新的认证匹配 Hello 可重新 `Up`。

时间全部由调用方以毫秒显式传入（`nowMs`），测试确定性可复现。

## API 速览

```cpp
#include "eigrpsec/eigrpsec.hpp"
using namespace eigrpsec;

GuardConfig config;                 // localAsn=100, localVrid=0, localK=默认 K1/K3
AdjacencyGuard guard(config);
Key key;
key.id = 1;
key.secret = {'s', 'e', 'c', 'r', 'e', 't'};
guard.addKey(key);

const IpAddress peer = IpAddress::ipv4({10, 0, 0, 2});

// 发送侧：构造带 HMAC-SHA256 认证 TLV 的签名 Hello（含 Parameters）
KValues k;                          // 默认 K1=1,K3=1, Hold=15
EigrpHeader header;                 // version 与 opcode 默认即 v2/Hello
header.autonomousSystem = 100;
header.virtualRouterId = 0;
std::vector<Tlv> tlvs = { Tlv{kTlvParameters, encodeParametersValue(k)} };
std::vector<uint8_t> packet =
    signEigrpPacket(header, tlvs, peer, key, /*keySequence=*/1);

// 接收侧：一行完成 解析+校验和+认证+策略+状态机
GuardDecision decision = guard.handlePacket(packet, peer, /*nowMs=*/1000);
if (decision.accepted) {
    // decision.event: established / maintained / init-resync / goodbye / ...
} else {
    // decision.reason 为 RejectReason 枚举，rejectReasonCode() 得到稳定码
}

guard.expireHoldTimers(/*nowMs=*/16000);
const NeighborContext* context = guard.findNeighbor(makeNeighborKey(peer, 100, 0));
```

更完整的用法见 `examples/attack_demo.cpp` 与 `tests/test_adjacency.cpp`。

## 测试覆盖矩阵

| 任务要求场景 | 测试用例（`tests/`） |
| --- | --- |
| SHA-256/HMAC-SHA256 标准向量与签验 | `sha256_known_answer_vectors`、`hmac_sha256_rfc4231_vectors`、`sha256_sign_verify_roundtrip_and_wire_shape` |
| 合法/篡改报文校验和 | `checksum_rfc1071_example_and_odd_length`、`valid_hello_roundtrip_and_checksum`、`checksum_tamper_is_detected` |
| HMAC 篡改（头/TLV/摘要/源地址/AS） | `tampered_header_tlv_and_digest_fail_hmac`、`source_address_and_as_binding_enforced` |
| MD5 认证降级拦截 | `md5_downgrade_and_unknown_type_blocked`、`missing_authentication_rejected` |
| 重复认证 TLV / 截断 TLV 边界 | `duplicate_authentication_tlv_rejected`、`authentication_tlv_internal_truncation_rejected`、`tlv_length_bounds_and_exact_alignment` |
| 伪造 Goodbye/Init 防撕裂 | `forged_goodbye_and_init_never_reset_up_neighbor` |
| 过期 Init/Goodbye 重放 | `replayed_init_and_goodbye_rejected_no_tearing`、`cr_mode_sequence_replay_tracked`、`ack_value_expectation_validated` |
| 源地址伪造绑定 | `source_spoofing_breaks_hmac_binding_and_isolation`、`ipv6_neighbor_identity_and_binding` |
| K/AS/VRID 一致性 | `k_values_as_and_vrid_mismatch_have_explicit_reasons` |
| Hold 定时器与邻居隔离 | `unauthenticated_packets_never_establish_or_refresh_timer`、`hold_timers_are_isolated_per_neighbor_identity` |
| 多密钥轮换/时间窗 | `multi_key_rotation_time_windows`、`multi_key_rotation_through_state_machine`、`unknown_key_window_and_wrong_secret` |
| 路由更新认证后才入状态机 | `route_updates_enter_state_machine_only_after_auth` |
| 端到端攻击推演 | `examples/attack_demo.cpp`（ctest `attack_demo`） |

测试框架为仓库自带的极简注册式框架（`tests/test_framework.hpp`），无第三方依赖；
`ctest` 运行 `unit_tests` 与 `attack_demo` 两个用例。

## 验证环境

- macOS（arm64，Apple Clang 21.0，`-std=c++17`）；
- CMake 4.2.1 与 Command Line Tools；
- 结果：`eigrp_tests` 32/32 用例通过、226/226 检查通过；`eigrp_demo` 全部安全不变量成立；
  `scripts/build_and_test.sh` 以 `-Wall -Wextra -Wpedantic -Wshadow` 零警告通过。

## 设计说明与边界

- 本组件聚焦控制面安全（解析、认证、邻接策略），不实现 DUAL 有限状态机、
  路由计算或完整路由 TLV 语义；路由 TLV 仅做 framing、计数与准入。
- Authentication TLV 的字段布局在任务给定字段（Auth Type/Key Size/Key ID/
  Key Sequence/摘要）基础上，采用与现网 Cisco SHA-256 抓包一致的 8 字节
  保留 Nullpad 与 u32 Key ID/Key Sequence 宽度；本库签名与验签严格自洽，
  解析器对长度不一致采取拒绝策略。
- 所有时间戳由调用方注入，便于在单元测试中确定性验证时间窗与 Hold 超时。
