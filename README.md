# erp6696 — 纯 C++17 EAP-ERP 服务端认证引擎

面向 WLAN AC 快速漫游（Fast BSS Transition / 快速重认证）子系统的嵌入式
认证引擎，零第三方依赖（仅使用 C++17 标准库），实现 **RFC 6696**
（EAP Extensions for the EAP Re-authentication Protocol, ERP）服务端
验证流程，并按 **RFC 5295** 以 HMAC-SHA-256 PRF+ 派生密钥层级。

## 能力概览

- 大端二进制解析/构建 `Code=5` EAP-Initiate/Re-auth 与 `Code=6`
  EAP-Finish/Re-auth：EAP 头（Code/Identifier/Length）、Flags 字节、
  16 位无符号 SEQ、Type-Length-Value 序列、尾部单字节 Cryptosuite 与
  Authentication Tag。
- 严格结构校验：定长头/Length 一致性、Code 白名单、Flags 保留位与
  按 Code 区分的合法组合、TLV 长度越界/截断/尾随字节、尾部
  Cryptosuite↔Tag 长度几何解析。
- 密码学：自研 SHA-256 与 HMAC-SHA-256（含 RFC 4231 已知向量测试）；
  RFC 5295 PRF+ KDF；完整密钥链
  `EMSK → DSRK(domain) → rRK → rIK / rMSK`，标签为 HMAC-SHA256 截断
  （默认 suite `2 = HMAC-SHA256-128`，16 字节；解析器同时识别
  suite 1/3 的 8/32 字节标签）。
- `keyName-NAI = keyName@realm` 归属绑定：NAI 语法校验、按
  `keyName@realm` 注册/查找域凭证，DSRK 以 realm 为域上下文，
  跨域密钥天然隔离；标签常量时间比较。
- 每对端（按已认证 NAI）维护 SEQ 单调递增窗口：模 2^16 前向判定，
  拦截重复（Replay）、回退（Rollback）并支持 65535→0 回绕；SEQ 状态
  仅在标签验证通过后提交，防止未认证报文推进水位。
- Cryptosuite 策略白名单：默认仅启用 RFC 6696 强制的
  HMAC-SHA256-128；`HMAC-SHA256-64`（弱算法降级）、Reserved/未知
  suite 及未启用的 SHA256-256 一律拒绝。
- 服务端入口 `ErpServer::process()`：解析 → 标志/套件策略 → NAI 绑定 →
  派生密钥 → 验签 → SEQ 窗口 → 生成带标签的 Code 6 成功 Finish
  （R=0，回显 Identifier/SEQ，按 L 位携带 rRK/rMSK 生命周期 TLV），
  并交付会话 `rMSK` 给认证器。

## 目录结构

```
include/erp6696/erp6696.hpp   公共 API（常量、错误码、Packet、ErpServer）
src/sha256.cpp                SHA-256 / HMAC-SHA-256 / 常量时间比较 / hex
src/kdf.cpp                   RFC 5295 PRF+ KDF 与 DSRK/rRK/rIK/rMSK 派生
src/wire.cpp                  大端读写、TLV 解析、尾部定位、PacketBuilder、验签
src/engine.cpp                ErpServer：策略、NAI 绑定、SEQ 窗口、Finish 生成
tests/erp_tests.cpp           17 组 / 5800+ 断言的完整单元测试（自带迷你框架）
examples/end_to_end.cpp       端到端演示（正常重认证 + 四类阻断）
CMakeLists.txt                静态库 erp6696 + erp_tests(CTest) + erp_demo
```

## 构建与测试

需要 C++17 编译器（已在 Apple clang 21 / macOS 与 CMake 4.x 验证）。

```bash
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure   # 运行全部单元测试
./build/erp_tests                             # 直接运行，退出码非 0 即失败
./build/erp_demo                              # 端到端场景演示
```

干净构建默认开启 `-Wall -Wextra -Wpedantic -Wshadow -Wconversion`，
当前零警告。测试含 3000 轮随机/变异报文健壮性用例；另在
`-fsanitize=address,undefined -fno-sanitize-recover=all` 下全量通过。

> macOS 脚手架若 `/usr/bin/ar` 是失效的 xcode-select 桩，CMake 会自动
> 改用 `/Library/Developer/CommandLineTools/usr/bin/ar`（存在时）。

## 快速使用

```cpp
#include "erp6696/erp6696.hpp"
using namespace erp6696;

ErpServer server;
server.register_peer(PeerCredential{"fast-user", "roam.example.com", emsk});

// 对收到的完整 EAP-ERP 报文（Code 5）：
ServerProcessResult r = server.process(datagram.data(), datagram.size());
if (r.accepted) {
    deliver_rmsk_to_ap(r.keys.rmsk);   // 会话密钥，用于后续 802.11 关联
    send_to_peer(r.finish_packet);     // Code 6 EAP-Finish/Re-auth
} else {
    // r.error 为 SeqReplay / SeqRollback / UnsupportedCryptosuite /
    // UnknownPeer / AuthTagMismatch / TlvLengthOutOfBounds / IllegalFlags ...
}
```

测试侧可用 `PacketBuilder` 构造带标签报文：

```cpp
KeyHierarchy k = derive_key_hierarchy(emsk, "roam.example.com", seq,
                                      Cryptosuite::HmacSha256_128);
PacketBuilder b(kCodeInitiateReauth, id, /*flags=*/0x20, seq);
b.add_key_name_nai("fast-user@roam.example.com");
b.add_lifetime_tlv(TlvType::RrkLifetime, 86400); // 仅构建响应时使用
Bytes packet = b.build(k.rik);                     // 自动附加 cs=2 与 16B tag
```

## 规范对照

| 需求 / RFC 条目 | 实现位置 | 测试 |
| --- | --- | --- |
| Code 5/6、Flags R/B/L、SEQ u16、TLV、Cryptosuite、Tag（RFC 6696 §4.1–4.4） | `src/wire.cpp`、`include/erp6696/erp6696.hpp` | `golden packet wire conformance`、`flag combination validation` |
| TLV 长度越界/截断/尾随 | `walk_tlvs` + 尾部候选解析 | `TLV length out-of-bounds`、`random/mutated input robustness` |
| B/L 非法组合、保留位 | `validate_flags`（Code5 仅 B/L；Code6 仅 R） | `flag combination validation` |
| Cryptosuite 降级/禁用 | `ServerConfig::enabled_cryptosuites` 白名单 | `cryptosuite downgrade blocked`、`cryptosuite policy enablement` |
| DSRK/rRK/rIK/rMSK（RFC 6696 §4.5/4.6 + RFC 5295） | `src/kdf.cpp` | `RFC5295 KDF golden chain...`（与 Node crypto 独立向量逐字节一致） |
| keyName-NAI 归属绑定 / 跨域混淆 | `parse_key_name_nai`、`ErpServer` 凭证表 | `cross-domain keyName-NAI binding` |
| SEQ 单调窗口 / 重放 / 回退 / 回绕 | `SeqWindow` | `SEQ replay/rollback/wrap`、`per-peer SEQ windows` |
| Authentication Tag 校验 | `verify_authentication_tag`（常量时间） | `authentication tag tamper detection`、黄金向量 |
| 正常快速重认证端到端 | `ErpServer::process` + Finish 构建 | `normal fast re-auth (golden vector)`、`normal re-auth lifetimes + bootstrap` |

黄金向量（固定 EMSK `000102…1f`、NAI `erp-key-0001@example.com`、
SEQ=1、suite=2）由 Node.js `crypto` 按同一 RFC 5295 PRF+ 构造独立计算，
本库构建出的完整 50 字节报文与标签与其逐字节相同；SHA-256/HMAC 另含
NIST/RFC 4231 公开已知向量。

## 设计说明与边界

- 本引擎实现**服务端验证与 Finish 生成**；`parse_packet` 同时完整支持
  Code 6 解析与标签校验，可用于对端侧验证响应。
- 默认密钥长度为 32 字节（HMAC-SHA256 输出长度，亦满足 RFC 6696
  “派生密钥长度等于父密钥长度”）；KDF 实现支持任意 ≤65535 字节输出。
- DSRK 的 RFC 5295 上下文采用 realm（NAI 域部分）UTF-8 字节作为域标识；
  部署时可按 AC/AAA 域模型替换为 RFC 1035 域名线编码，不影响校验流程。
- 安全顺序：结构/标志 → 套件策略 → NAI 绑定 → 密钥派生 → 标签验证 →
  SEQ 提交 → 生成响应；任何一步失败都不更新 SEQ 水位。
- 未实现 RFC 6630 ERP/AAK 的 E=0x10 早认证扩展与 Authorization
  Indication/ Cryptosuite-List 等可选 TLV 的语义处理（解析器可容忍其
  存在但严格标志策略会拒绝 E 位）；这些不在本次任务范围内。

## 任务原文

无线接入控制器（WLAN AC）的快速漫游子系统拟嵌入一个纯 C++17 零第三方依赖的认证引擎，实现 RFC 6696 定义的 EAP-ERP（EAP Re-authentication Protocol）服务端验证流程。引擎需解析大端二进制格式的 EAP-Initiate/Re-auth 与 EAP-Finish/Re-auth 报文（含 Code=5/6、Flags R/B/L 位、16 位无符号 SEQ、TLV 序列及尾部 Cryptosuite 与 Authentication Tag），支持按 RFC 6696 规范以 HMAC-SHA256 派生域专用根密钥 DSRK、rRK、rIK 与会话 rMSK，并完成 keyName-NAI（keyName@realm）归属绑定。实现须严格维护每对端 SEQ 单调递增窗口，拦截 SEQ 回退或重复重放、Cryptosuite 降级至禁用算法、跨域伪造 keyName-NAI、超长/截断 TLV 长度越界以及 B/L 标志位非法组合。交付可编译库源码与完整单元测试，验证正常快速重认证、SEQ 重放、算法降级与跨域混淆阻断。
