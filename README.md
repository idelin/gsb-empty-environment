# PANA (RFC 5191) 双向协议引擎 — 纯 C++17 / 零依赖

面向网络接入控制（NAC）代理宿主嵌入的 PANA（Protocol for Carrying
Authentication for Network Access，RFC 5191）客户端（PaC）与认证代理
（PAA）双向协议引擎。仅使用 C++17 标准库实现，不依赖 OpenSSL、Boost 或
任何第三方库；内置 SHA-256、HMAC-SHA-256 与 IKEv2 风格 PRF+。

## 能力概览

- **报文编解码**：严格解析/构造 16 字节固定报头（Reserved 全零、
  Message Length、16 位 Flags 中 R/S/C/A/P/I 位、16 位 Message Type、
  32 位 Session Identifier、32 位 Sequence Number）。
- **AVP 列表**：RFC 5191 §10.3 布局 `Code(4)+Flags(1)+Reserved(1)+Length(2)`
  （Length 仅计 Value），支持 `V` Vendor 标志与可选 Vendor-Id；逐 AVP
  校验长度边界、4 字节对齐与末尾填充字节全零、AVP 保留字节/标志保留位。
- **密码学**：FIPS 180-4 SHA-256、RFC 2104 HMAC-SHA-256、RFC 4306 PRF+；
  按 RFC 5191 形态派生 `PANA_AUTH_KEY = PRF+(MSK, PaC_nonce | PAA_nonce |
  Session_ID | Key_ID)`（本引擎采用 HMAC-SHA-256 配置档，密钥 32 字节）；
  AUTH AVP 覆盖“AUTH 值置零的完整报文”，常量时间验签。
- **完整状态机**：`PCI` → `PAR(S)/PAN(S)`（算法协商 + Nonce + 首个 AUTH
  密钥确认）→ 任意 `PAR/PAN` EAP 轮 → `PAR(C)/PAN(C)`（Result-Code、
  Session-Lifetime、Key-Id、AUTH）→ 接入态；`PTR/PTN` 终止；`PNR(P)/PNA(P)`
  保活 ping 与 `PNR(A)/PNA(A)` 再认证触发。PaC 与 PAA 角色由同一个
  `pana::PanaEndpoint` 承载。
- **强制安全策略**：
  - 请求序列号严格锁步 `1,2,3,…`（每个新请求 `high-water+1`），应答回显
    请求序列号；错序/缺口/旧序号一律拒绝；仅允许“最近一个请求”的同字节
    重传幂等返回缓存应答。
  - Session Identifier 全会话强绑定；PCI 必须 sid=0，PAR(S) 由 PAA 分配。
  - 完成报文（C 位）以及密钥建立后的所有报文必须携带有效 AUTH，否则
    `AuthMissing`/`AuthInvalid`，状态不得跃迁到 Established。
  - 非法标志矩阵（如 `S` 与 `C` 同置、`S/C` 用于非 PAR/PAN、`A/P` 用于
    非 PNR/PNA、`I` 用于非 PAR、应答置 R、保留标志位非零）在解码期拒绝。
  - 固定报头 Reserved、Flags 保留位、AVP Reserved、对齐填充中的非零字节
    均按走私攻击拒绝。
  - 每会话 ReplayCache（SHA-256 报文摘要）+ 序号窗口 + 会话密钥/Nonce
    绑定，阻断陈旧重放与跨会话 AVP/报文重放。
  - `Transcript` 以哈希链记录双方有序报文，回环两端链哈希必须一致；
    任一字节篡改/乱序都会破坏链或 AUTH。

## 目录结构

```
CMakeLists.txt              顶层构建（静态库 pana_engine + 测试 + 演示）
include/pana/
  common.hpp                字节序、Bytes、错误码/异常、随机源、常量时间比较
  sha256.hpp                SHA-256 / HMAC-SHA-256 / PRF+
  avp.hpp                   AVP 模型与严格解析
  message.hpp               16 字节报头、标志矩阵、消息编解码
  auth.hpp                  PANA_AUTH_KEY 派生与 AUTH 签名/验签
  replay.hpp                报文摘要重放缓存
  transcript.hpp            协商转录哈希链
  endpoint.hpp              PaC/PAA 双向状态机（嵌入宿主的主要 API）
src/                        上述模块实现
tests/                      零依赖迷你测试框架 + 61 个单元测试
examples/loopback_demo.cpp  完整回环会话演示（同时注册为 CTest）
```

## 构建与测试

要求 CMake ≥ 3.16 与支持 C++17 的编译器（已在 Apple clang 21 / CMake 4.2
验证；亦适用 GCC/Clang/Linux）。

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

直接运行测试二进制（支持按名称子串过滤）：

```sh
./build/tests/pana_tests            # 全部 61 个用例
./build/tests/pana_tests security   # 只跑名称含 security 的用例
./build/pana_loopback_demo          # 端到端回环演示
```

CTest 注册了两个用例：`pana_unit_tests`（状态跃迁、AUTH 验签、重放阻断、
报文/AVP 校验、密码学向量）与 `pana_loopback_demo`。

> 沙箱 macOS 上 `/usr/bin/ar` 可能是失效的 xcode-select 占位程序；
> 顶层 CMake 会解析编译器真实路径并优先使用 Command Line Tools 自带的
> `ar/ranlib`，无需额外配置。

## 嵌入用法（速览）

```cpp
#include "pana/endpoint.hpp"
using namespace pana;

PanaConfig cfg;
cfg.role = Role::Client;                 // 或 Role::Agent
cfg.msk  = /* EAP 方法导出的 32/64 字节 MSK */;
cfg.rng  = std::make_shared<SystemRandom>();
PanaEndpoint ep(cfg);

Bytes outgoing = ep.initiateClient();   // PaC 发送 PCI
// 通过 UDP（RFC 5191 端口 716）/任意载体发送 outgoing；收到对端数据后：
ReceiveResult r = ep.receive(incomingDatagram);
if (!r.accepted) { /* r.error / r.errorText 记录安全拒绝原因 */ }
if (!r.reply.empty()) sendToPeer(r.reply);   // 状态机自动应答（PAN/PTN/PNA）

// 主动驱动：ep.sendAuthRound(eapPayload)、ep.sendCompletion(...)、
// ep.sendPing()、ep.sendReauthNotify()、ep.sendTermination(...)。
// ep.established()、ep.state()、ep.transcript().chainHash() 可用于宿主策略。
```

引擎为单会话、单线程使用设计；每个 PANA 会话对应一个 `PanaEndpoint`
实例。输入字节全部经过严格校验，`receive()` 不向调用方抛出协议异常
（内部捕获并转化为 `ReceiveResult{accepted=false, error=...}`）。

## 测试覆盖与需求对照

| 需求 | 实现位置 | 代表测试 |
| --- | --- | --- |
| 16 字节报头/Reserved/长度/标志位/类型/SID/Seq | `src/message.cpp` | `header_fixed_layout_offsets`、`reject_nonzero_header_reserved`、`flag_masks_map_to_wire_bits` |
| 4 字节对齐 AVP、Vendor、长度边界、零填充 | `src/avp.cpp` | `avp_vendor_flag_carries_vendor_id`、`avp_reject_nonzero_padding`、`avp_reject_length_overrun` |
| HMAC-SHA-256 / PRF+ / PANA_AUTH_KEY | `src/sha256.cpp`、`src/auth.cpp` | `sha256_nist_*`、`hmac_sha256_rfc4231_*`、`prf_plus_chain_extends_correctly`、`derive_auth_key_uses_rfc5191_seed_layout` |
| AUTH 签名/验签/篡改检测 | `src/auth.cpp`、`src/endpoint.cpp` | `auth_attach_and_verify_roundtrip`、`auth_detects_tampered_header_and_avp_bytes`、`security_completion_with_bad_auth_is_blocked` |
| PCI/PAR-PAN/PTR-PTN/PNR-PNA 状态机 | `src/endpoint.cpp` | `fsm_full_handshake_states_and_lockstep_sequences`、`fsm_agent_initiated_completion_then_agent_terminates`、`fsm_rejected_result_code_does_not_establish` |
| 序列号锁步与应答回显 | `checkRequestSequence`/`checkResponseSequence` | 全流程 seq 断言、`security_response_sequence_mismatch_rejected`、`fsm_retransmit_of_outstanding_request_is_idempotent` |
| 会话 ID 强绑定 | 各 handler 的 session 校验 | `security_session_id_binding_enforced`、`security_cross_session_auth_avp_replay_fails` |
| 完整协商转录校验 | `include/pana/transcript.hpp` | `transcript_chain_detects_reorder_or_tamper`、`security_full_session_transcript_hashes_match_and_verify` |
| 非法标志组合阻断 | `PanaMessage::validateFlags` | `reject_illegal_flag_combinations`、`security_illegal_s_c_combo_blocked_at_engine` |
| 无有效 AUTH 的完成报文阻断 | `handlePar/handlePan` 安全门 | `security_completion_par_without_auth_is_blocked`、`security_completion_pan_without_auth_is_blocked` |
| 保留位/填充走私阻断 | 解码期校验 | `security_reserved_and_padding_smuggling_blocked_at_engine`、`avp_reject_nonzero_reserved_byte` |
| 陈旧/跨会话重放阻断 | `ReplayCache` + 序号窗口 + 密钥绑定 | `security_stale_sequence_replay_is_blocked`、`security_cross_session_auth_avp_replay_fails`、`replay_cache_detects_identical_digests`、`security_mismatched_msk_causes_auth_failure` |
| CMake 构建 + 单元测试 | `CMakeLists.txt`、`tests/` | `ctest`：61 个用例全部通过；ASan+UBSan 构建亦无报告 |

## 规范说明

报文线格式与 AVP 编号遵循 RFC 5191（AVP：AUTH=1、EAP-Payload=2、
Integrity-Algorithm=3、Key-Id=4、Nonce=5、PRF-Algorithm=6、
Result-Code=7、Session-Lifetime=8、Termination-Cause=9；消息类型
PCI=1…PNA=7；Result-Code 0=Success/1=AuthenticationRejected/
2=AuthorizationRejected）。RFC 5191 基线强制 HMAC-SHA1-160 与
PRF-HMAC-SHA1；本引擎按任务要求实现 HMAC-SHA-256 / PRF+-HMAC-SHA-256
配置档（算法 AVP 中使用引擎常量 `INTEGRITY_ALG_HMAC_SHA256_256` /
`PRF_ALG_HMAC_SHA256`），状态机与校验纪律与 RFC 5191/RFC 5609 一致。
EAP 载荷对 PANA 引擎为不透明字节，由宿主的 EAP 模块经
`eapResponder` 回调或 `sendAuthRound()` 注入。
