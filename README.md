# TLS 1.3 Guard

零外部依赖的 C++17 TLS 1.3（RFC 8446）原始记录与握手字节流核验库，面向零信任应用交付网关、审计代理和 TLS 拦截核心。库只使用 C++ 标准库，可静态链接进代理进程。

## 能力范围

- 严格解析 5 字节 TLS Record Header：`ContentType`、`legacy_record_version`、`length <= 16384`。
- 守卫层校验 TLS 1.3 记录兼容版本 `legacy_record_version` 为 `0x0301`（初始 ClientHello 兼容值）或 `0x0303`。
- 增量切分 Record；Handshake 帧支持跨多个 Record 重组，以及单个 Record 内多条消息切分。
- `HandshakeReassembler` 按 `Plaintext`/`Protected` 密钥阶段隔离重组缓冲，拒绝未完成片段跨阶段合并。
- 跟踪 ClientHello、ServerHello/HelloRetryRequest、CCS、受保护飞行和客户端受保护记录的顺序。
- 严格解析 ClientHello/ServerHello 扩展：拒绝重复扩展类型、长度越界和嵌套字段截断。
- 校验 ClientHello `supported_versions (43)` 包含 TLS 1.3 `0x0304`，ServerHello 选择 `0x0304`。
- 识别 ServerHello.random 末 8 字节的 RFC 8446 降级哨兵 `44 4F 57 4E 47 52 44 00/01`。
- 强制 `pre_shared_key (41)` 位于 ClientHello 扩展最后一位，并要求 `psk_key_exchange_modes (45)` 存在。
- 校验 PSK 身份、binder 配对和 `obfuscated_ticket_age` 模 `2^32` 反混淆后的年龄窗口。
- 使用共享 `(ticket_id, binder)` 滑动窗口阻断跨连接 0-RTT 重放。
- 提供上层请求门禁，默认禁止 `POST`、`DELETE` 在 0-RTT Early Data 阶段执行；方法集合可配置。
- 内置无第三方测试框架的单元测试和 CTest 目标。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

也可以直接使用要求的严格告警参数编译测试：

```sh
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror \
  -Iinclude \
  tests/test_tls13_guard.cpp \
  src/status.cpp src/security.cpp src/records.cpp \
  src/handshake.cpp src/guard.cpp \
  -o tls13_guard_tests
./tls13_guard_tests
```

当前测试包含 232 项检查，覆盖合规 TLS 1.3 握手、逐字节流式输入、跨 Record 重组、降级哨兵、PSK 置尾、重复扩展、非法记录版本、CCS 载荷/泛洪、0-RTT 年龄窗口、重放窗口和非幂等请求阻断。

## 嵌入示例

```cpp
#include "tls13_guard/tls13_guard.hpp"

using namespace tls13_guard;

GuardPolicy policy;                 // 可调整记录上限、CCS 次数、年龄窗口和拦截方法
TicketRegistry tickets;             // 由票据系统填充 ticket_id / age_add / issued_at_ms
ReplayWindow replay(policy.replay); // 可在多个 Guard/连接间共享

TicketInfo ticket;
ticket.ticket_id = ticket_bytes;
ticket.age_add = age_add;
ticket.issued_at_ms = server_now_ms - ticket_age_ms;
tickets.upsert(ticket);

Tls13Guard guard(policy, tickets, replay);

Status client_status = guard.feed_client_to_server(client_tls_bytes, now_ms);
if (!client_status.ok()) {
    // client_status.code 可区分降级、PSK 顺序、年龄、重放、乱序等原因。
    reject_or_audit(client_status);
}

Status server_status = guard.feed_server_to_client(server_tls_bytes, now_ms);
if (!server_status.ok()) {
    reject_or_audit(server_status);
}

if (guard.report().early_data_gate_passed) {
    Status request_status = guard.check_early_data_request("POST");
    if (!request_status.ok()) {
        block_early_data_request(request_status);
    }
}
```

每个 `Tls13Guard` 实例对应一个被审计的双向流；`TicketRegistry` 和 `ReplayWindow` 可由多个流共享，以实现跨连接票据年龄校验和重放检测。注册表与重放窗口内部带互斥锁；单个 `Tls13Guard` 实例不应被多个线程同时驱动。

## 模块布局

- `include/tls13_guard/tls13_guard.hpp`：公共 API、数据结构、策略和状态码。
- `src/records.cpp`：Record Header 解析与增量分帧、Handshake Header 和重组器。
- `src/handshake.cpp`：ClientHello/ServerHello、扩展和 PSK 嵌套结构解析。
- `src/security.cpp`：票据年龄校验、滑动重放窗口和 HTTP 方法门禁。
- `src/guard.cpp`：双向协议状态机、顺序校验和攻击裁决。
- `tests/test_tls13_guard.cpp`：字节级构造器和全部安全场景测试。

库不实现 TLS 密钥派生或 AEAD 解密；受保护的 TLS 1.3 Handshake 内层消息在没有密钥时按 `ApplicationData` 密钥阶段边界处理。若代理核心已完成解密，可使用 `HandshakeReassembler` 按 `ProtectionPhase::Protected` 重组内层 Handshake 字节。

## 失败关闭原则

任何长度越界、重复扩展、版本不匹配、哨兵命中、PSK 位置错误、CCS 非法/泛滥、年龄越窗、重放或非幂等 Early Data 都会返回明确的 `ErrorCode`，并将当前 Guard 标记为失败。调用方应按审计策略拒绝连接、丢弃早期数据或触发告警；需要复用 Guard 时显式调用 `reset()`。
