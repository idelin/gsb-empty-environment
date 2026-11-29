# TLS 1.3 Record-Layer Guard

零外部依赖、可嵌入的 C++17 头文件库，覆盖 RFC 8446 服务端最容易出错的三块记录层安全逻辑：

- 0-RTT Early Data 的 32 位 `ticket_age` 还原、时钟偏差/票据寿命校验，以及双缓冲滚动时间片 Strike Register 防重放。
- 收发完全解耦的 `KeyUpdate` 世代状态机：`read_seq`/`write_seq` 独立归零、软限自动轮换、硬限熔断、入站更新频率限流。
- `TLSInnerPlaintext` 填充编解码、全零畸形记录检测，以及 `RECORD_OVERFLOW` 记录长度拦截。

所有头文件位于 `include/tls13/`，聚合头为 `include/tls13/tls13.hpp`。库目标 `tls13_record_guard` 是 INTERFACE 库，使用方只需链接该目标或把 `include/` 加入包含路径。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

CMake 会为库使用方自动加入：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

## 0-RTT Early Data

时间统一使用毫秒。`TicketInfo` 中的 `issued_at_ms`、`lifetime_ms` 与 `now_ms` 必须处于同一时间基准。

```cpp
#include "tls13/early_data.hpp"

tls13::TicketInfo ticket;
ticket.ticket_age_add = 0xFFFFFF00U;
ticket.issued_at_ms = now_ms - 384U;
ticket.lifetime_ms = 60'000U;

tls13::EarlyDataStrikeRegister::Config replay_config;
replay_config.slice_ms = 5000U;
replay_config.max_clock_skew_ms = 5000U;
tls13::EarlyDataStrikeRegister register_cache(replay_config);

auto decision = register_cache.evaluate(
    ticket, obfuscated_ticket_age, replay_id, now_ms);
if (!decision.allow_early_data) {
  // 平滑降级为完整 1-RTT 握手。
}
```

关键语义：

- `restore_ticket_age()` 通过 `uint64_t` 减法后掩码到 32 位，显式完成
  `ticket_age = (obfuscated_ticket_age - ticket_age_add) mod 2^32`。
- 票据寿命或 `[-max_clock_skew, +max_clock_skew]` 任一不满足，立即拒绝 0-RTT。
- 时间窗通过后才查询重放表；命中当前或上一时间片即判定重放，不插入新条目。
- 时间片只前进不后退。前进一片时 `current -> previous`，因此边界翻转前刚登记的
  ID 在翻转后仍能被命中；一次跨越多个时间片时两窗均已过期才统一清理；调用方
  时钟回退不会回滚窗口或清空当前防重放状态。
- 双缓冲至少保留一个完整时间片，因此构造时强制
  `slice_ms >= max_clock_skew_ms`：否则 ID 可能已离开防重放表，却仍通过
  票据年龄校验。
- `ReplayId` 由调用方从 `client_random` 或 Binder 摘要生成；同一次 0-RTT
  尝试必须使用稳定的 ID。
- `EarlyDataGate` 额外提供 `ticket_identity -> TicketInfo` 查找；未知票据返回
  `EarlyDataRejection::UnknownTicket`。

## KeyUpdate 世代状态

```cpp
#include "tls13/key_update.hpp"

tls13::KeyUpdateConfig config;
config.soft_limit = 1000;   // 每代密钥加密记录数软限
config.hard_limit = 2000;   // 每代密钥加密记录数硬限
config.update_rate_window_ms = 1000;
config.max_updates_per_window = 4;

tls13::KeyUpdateState keys(config);

auto permit = keys.acquire_write();
if (!permit.ok) {
  // permit.fatal / permit.alert：必须发送致命警报并停止写记录。
}
// permit.nonce() 是 (generation, sequence)。
// permit.key_update_emitted 为 true 时，调用方必须先使用
// permit.key_update_nonce（旧世代）发送 KeyUpdate，再发送 permit 对应记录。

auto received = keys.receive_key_update(
    tls13::KeyUpdateRequest::UpdateRequested, now_ms);
// 此时 read_generation 已递增且 read_seq == 0；write_seq 尚未变化。

// 继续用旧发送密钥排空尚未发送的明文后：
auto reply = keys.send_key_update_reply();
// reply.key_update_nonce 使用旧发送世代；成功后 write_generation 递增，
// write_seq 归零。
```

关键语义：

- `write_generation` 和 `read_generation` 完全独立；发送或接收 `KeyUpdate`
  只改变各自方向。
- 每次发送 `KeyUpdate` 都占用旧发送世代的一个记录序号；切换新发送密钥后
  `write_seq = 0`。
- 接收任意记录（包括承载 `KeyUpdate` 的记录）前先调用 `acquire_read()` 消费旧
  接收世代序号；若是 `KeyUpdate`，随后调用 `receive_key_update()` 完成接收密钥
  轮换与 `read_seq = 0`。
- 收到 `update_requested` 先切换接收密钥并令 `read_seq = 0`，同时允许调用方
  继续使用旧发送密钥排空待发明文，直到发送 `update_not_requested` 回复。
- 软限触发的自动 `KeyUpdate` 如果发生在等待回复期间，会作为
  `update_not_requested` 回复并清除待回复状态。
- 入站 `KeyUpdate` 使用滑动窗口限流；超限返回致命
  `unexpected_message`，不递增世代，避免恶意对端以高频密钥派生耗尽 CPU。
- 每个方向每代密钥都有硬限；写侧硬限、`seq == UINT64_MAX`、世代耗尽均熔断为
  致命 `internal_error`，不会发放可复用 `(Key, Nonce)`。读侧超硬限或序号回绕
  同样熔断。
- `RecordNonce{generation, sequence}` 是 `(Key, Nonce)` 的唯一标识；同一世代内
  序号只增不减，换世代后序号才归零。

默认 AEAD 限额：

- `kAeadSoftLimitDefault = 2^24 = 16,777,216` 条记录。
- `kAeadHardLimitDefault = floor(2^24.5) = 23,726,566` 条记录。

## TLSInnerPlaintext 与记录长度

```cpp
#include "tls13/inner_plaintext.hpp"

auto encoded = tls13::encode_inner_plaintext(
    content, tls13::ContentType::ApplicationData, padding_length);
if (!encoded.ok) {
  // encoded.alert == RecordOverflow / UnexpectedMessage
}

auto decoded = tls13::decode_inner_plaintext(encoded_view);
if (!decoded.ok) {
  // 全零明文、非法 ContentType -> UnexpectedMessage
  // 明文超过 16384 -> RecordOverflow
}
```

解码器从末尾跳过零填充，最后一个非零字节是真实 `ContentType`，其前缀为内容。
全零输入（包括空输入）返回 `unexpected_message`。`validate_ciphertext_length()`
拒绝大于 `16384 + 256` 的密文；`validate_record_lengths()` 同时检查明文与密文。

## 测试覆盖

`tests/test_tls13.cpp` 包含以下回归用例：

- `ticket_age_add` 接近 `0xFFFFFFFF` 时的 32 位模减跨回绕还原。
- 时钟偏差边界、票据过期、未知票据、重放拒绝。
- 时间片翻转瞬间（以及跨多片、时钟回退）不产生重放窗口穿透。
- 服务端/客户端收发异世代交错通信、旧发送密钥排空、回复后再轮换。
- 软限自动 `KeyUpdate`、硬限熔断、KeyUpdate 记录本身占用旧序号且无 Nonce 重用。
- 入站 `KeyUpdate` 滑动窗口限流与非法消息处理。
- 填充编解码、尾部内容零字节保留、全零畸形记录。
- 16384/16385 明文与 16640/16641 密文的 `RECORD_OVERFLOW` 边界。

## 使用约束

- 状态机不是线程安全的；同一连接应由单一线程驱动，或由调用方加锁。
- `now_ms` 应来自单调时钟。0-RTT 接收时间片回退时状态机会保留当前窗口，不会回滚。
- 本库不实现 AEAD、HKDF 或证书验证；它只负责记录层状态、计数与边界判定。
- `soft_limit == hard_limit` 合法；此时硬限优先，不会自动轮换。
