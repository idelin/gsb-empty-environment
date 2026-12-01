# SBC SIP/SDP 安全核验模块（C++17，零外部依赖）

面向企业 VoIP SBC 转发路径的内嵌安全核验库：直接解析原始 SIP/TCP（以及
SIP/TLS 解密后的）字节流与 `application/sdp` 报文体，拦截 SIP 请求走私、
明文 RTP 媒体降级、SDES/DTLS 策略绕过、Dialog CSeq 回放与 Contact/
Record-Route 内网重定向（SSRF/呼叫劫持）。

仅使用 C++17 标准库，无任何第三方依赖；解析器对畸形输入不抛异常，问题以
`sbc::Finding{code,message,severity,...}` 形式返回。

## 目录结构

- `include/sbc/common.hpp` — 字符串/Token 校验、严格十进制解析、IPv4/IPv6
  内网与保留地址分类（RFC 1918、环回、链路本地、CGNAT、多播、文档段等）。
- `include/sbc/sip.hpp` / `src/sip.cpp` — RFC 3261 请求行/状态行/头部解析、
  obs-fold 展开、紧凑头名归一化、Content-Length 冲突检测、TCP 流分帧与
  管道走私边界校验、事务不变量审计、`CSeqGuard` Dialog 单调追踪。
- `include/sbc/sdp.hpp` / `src/sdp.cpp` — RFC 4566 SDP 深度解析、安全传输
  策略（`RTP/SAVP`、`UDP/TLS/RTP/SAVPF` 等白名单）、SDES `a=crypto` 套件
  白名单与 `UNENCRYPTED_SRTP` 拦截、DTLS-SRTP `sha-256` 指纹与 `a=setup`
  校验、重复 `c=`/`m=` 行注入检测。
- `tools/sbc_audit.cpp` — 命令行核验工具（文件或 stdin，`--sdp` 直审 SDP，
  `--allow-host` 配置 Contact/Record-Route 跨源白名单）。
- `tests/` — 零依赖单元测试（`test_sip`、`test_sdp`、`test_stream`）与
  `tests/fixtures/` 端到端样本。

## 编译与测试

要求支持 C++17 的编译器（已在 Apple Clang 21 / `-std=c++17` 验证）。

```bash
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

构建目标：`sbc_security`（OBJECT 库，对象直接链接，不依赖 `ar`）、
`sbc_audit` CLI、`test_sip`/`test_sdp`/`test_stream` 三个测试二进制。
所有目标均以
`-std=c++17 -Wall -Wextra -Wconversion -Werror`
（CMake 中额外加 `-Wpedantic -Wsign-conversion`）编译，零警告。

不使用 CMake 时也可直接编译（模块即三个源文件）：

```bash
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude \
  tools/sbc_audit.cpp src/common.cpp src/sip.cpp src/sdp.cpp -o sbc_audit
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude -Itests \
  tests/test_sip.cpp src/common.cpp src/sip.cpp src/sdp.cpp -o test_sip
```

## CLI 用法

```bash
# 审计完整 SIP 字节流（自动深度解析 application/sdp 体）
./build/sbc_audit tests/fixtures/attack_cl_smuggle.sip
#   [ERROR] SIP_CONFLICTING_CONTENT_LENGTH ... ('Content-Length: 0' vs 'l: 41')
#   VERDICT: REJECT ; exit code 1

# 直接审计 SDP
./build/sbc_audit --sdp tests/fixtures/attack_unencrypted_srtp.sdp

# 强制 Contact/Record-Route 主机白名单（防跨源重定向）
./build/sbc_audit --allow-host core.example tests/fixtures/attack_cross_origin.sip

cat message.sip | ./build/sbc_audit -
```

退出码：`0` = ALLOW（无 Error 级 finding），`1` = REJECT，`2` = 用法/读取错误。

## 嵌入 API 示例

```cpp
#include "sbc/sbc.hpp"

// 1) 单条 SIP 消息（含 SDP 体）一次性审计
sbc::SipPolicy policy;                 // 默认启用全部严格策略
policy.contactHostAllowlist = {"core.example"}; // 可选：跨源重定向白名单
sbc::SipAuditResult result = sbc::auditSip(rawBytes, policy);
if (!result.ok) {
    for (const auto& f : result.findings) {
        // f.code / f.message / f.header / f.offset / f.severity
        rejectAndLog(f.code, f.message);
    }
}

// 2) TCP 字节流（可含多条管道消息），内含跨消息 CSeq 回放检测
sbc::TcpStreamResult stream = sbc::auditTcpStream(tcpBytes, policy);

// 3) 增量分帧（转发路径按 chunk 喂入）
sbc::Frame frame = sbc::frameSipMessage(chunk);
if (frame.needMore) { /* 等待更多字节 */ }
else { /* frame.message / frame.consumed */ }

// 4) 有状态 Dialog CSeq 单调追踪（可跨连接/消息复用）
sbc::CSeqGuard guard(policy);
auto rollbackFindings = guard.observe(message);

// 5) 单独审计 SDP
auto sdpFindings = sbc::auditSdpBytes(sdpBody, sbc::SdpPolicy{});
```

## 主要拦截码

SIP/分帧：

- `SIP_CONFLICTING_CONTENT_LENGTH` / `SIP_DUPLICATE_CONTENT_LENGTH`：多个
  Content-Length（含 `Content-Length` 与紧凑名 `l` 长短名混用、重复同值）。
- `SIP_CONTENT_LENGTH_INVALID`：CL 非严格十进制（含折叠注入的垃圾值）。
- `SIP_HEADER_NAME_INVALID` / `SIP_HEADER_MALFORMED` /
  `SIP_HEADER_VALUE_CONTROL_CHAR`：头名含空白/控制字符、缺少冒号等。
- `SIP_BAD_START_LINE` / `SIP_BAD_STATUS_CODE` / `SIP_BAD_METHOD` /
  `SIP_BAD_REQUEST_URI` / `SIP_VERSION_UNSUPPORTED`。
- `SIP_STREAM_BOUNDARY_MISMATCH` / `SIP_STREAM_TRUNCATED` /
  `SIP_MESSAGE_TRUNCATED`：CL 与实际边界错位、管道走私、截断。
- `SIP_VIA_BRANCH_MISSING` / `SIP_VIA_BRANCH_BAD_MAGIC` /
  `SIP_VIA_MALFORMED`：顶层 Via branch 必须以 `z9hG4bK` 开头。
- `SIP_MAX_FORWARDS_ZERO` / `SIP_MAX_FORWARDS_INVALID` /
  `SIP_MISSING_HEADER`：Max-Forwards 非负且未归零、必需头缺失。
- `SIP_CSEQ_MALFORMED` / `SIP_CSEQ_METHOD_MISMATCH` /
  `SIP_CSEQ_ROLLBACK`：CSeq 语法、方法与请求行一致、同 Dialog 单调递增。
- `SIP_CONTACT_PRIVATE_TARGET` / `SIP_RECORD_ROUTE_PRIVATE_TARGET`：
  Contact/Record-Route 指向内网/保留地址（SSRF）。
- `SIP_CONTACT_CROSS_ORIGIN` / `SIP_RECORD_ROUTE_CROSS_ORIGIN`：
  目标主机不在 `contactHostAllowlist`（恶意跨源重定向/呼叫劫持）。

SDP/媒体：

- `SDP_PLAINTEXT_RTP_DOWNGRADE`：`RTP/AVP`/`RTP/AVPF`/`UDP/RTP/AVP` 等
  明文配置（且不会把 `RTP/SAVP` 误判为 AVP）。
- `SDP_UNSAFE_TRANSPORT_PROFILE`：不在安全传输白名单
  （`RTP/SAVP`、`RTP/SAVPF`、`UDP/TLS/RTP/SAVP(SAVPF)`、
  `TCP/TLS/...`、`DCCP/TLS/...`）。
- `SDP_CRYPTO_UNENCRYPTED_SRTP`：`a=crypto` 携带 `UNENCRYPTED_SRTP` /
  `UNENCRYPTED_RTP` 绕过参数。
- `SDP_CRYPTO_WEAK_SUITE` / `SDP_CRYPTO_SUITE_NOT_ALLOWED` /
  `SDP_CRYPTO_MALFORMED`：弱套件（如 `AES_CM_128_HMAC_SHA1_32`、NULL/DES）
  或不在强套件白名单（默认 `AES_CM_128_HMAC_SHA1_80/256`、
  `AEAD_AES_128/256_GCM`）。
- `SDP_FINGERPRINT_WEAK_ALGORITHM` / `SDP_FINGERPRINT_MALFORMED` /
  `SDP_DTLS_FINGERPRINT_MISSING` / `SDP_DTLS_SETUP_MISSING` /
  `SDP_SETUP_INVALID` / `SDP_DTLS_REQUIRED`：DTLS-SRTP 必须使用
  `sha-256` 且摘要为 64 个十六进制字符，`a=setup` 取
  `active/passive/actpass/holdconn`。
- `SDP_DUPLICATE_C_LINE` / `SDP_DUPLICATE_M_LINE`：同一作用域重复 `c=`
  或重复 `m=<media>` 段（注入媒体流劫持）。
- `SDP_MALFORMED_LINE` / `SDP_VERSION_INVALID` / `SDP_NO_MEDIA` 等结构问题。

## 测试覆盖的攻击场景

- 长短名 `Content-Length` 混用的请求走私（单消息与 TCP 流两条路径）。
- obs-fold 多行折叠：合法折叠正确展开（跨折叠的 Via branch），折叠内伪装
  头部不会形成第二个 CL，折叠污染 CL 值被拒绝。
- SDP `m=audio ... RTP/AVP` 明文降级（含 AVPF/UDP 前缀变体）。
- `a=crypto` 强套件 + `UNENCRYPTED_SRTP` 的加密绕过。
- CSeq `2 → 3 → 1` 回退重放拦截（`CSeqGuard` 与 `auditTcpStream`）。
- 另覆盖：重复 CL 同值、头名空白/控制字符、Via magic、MF=0、CSeq 方法
  错配、RFC1918/环回/IPv6 ULA/文档段 Contact 与 Record-Route、跨源白名单、
  DTLS 指纹/setup 校验、弱套件、重复 c/m、CL 边界错位、截断与 LF 容忍。

运行 `ctest --test-dir build --output-on-failure` 可复现全部 11 个 CTest
用例：3 个单元测试二进制（共 35 个测试用例 / 143 项断言）加 8 个 CLI
夹具端到端用例（含 `--allow-host` 跨源白名单）。
