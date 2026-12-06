# mavlink_guard

面向无人机地面控制站（GCS）和飞控数传网关的零外部依赖 C++17 校验库。它在将
MAVLink v2 帧交给指令解包逻辑之前，完成结构解析、CRC 完整性校验、签名认证、
强制签名策略和按 `link_id` 的防重放过滤。

## 能力

- 按字节解析 `0xFD` MAVLink v2 头：`payload_len`、`incompat_flags`、
  `compat_flags`、`seq`、`sysid`、`compid` 和 24 位小端 `msgid`。
- 内置 SHA-256 与 MAVLink 使用的 CRC-16/MCRF4XX（X.25 多项式、反射、初始值
  `0xFFFF`，协议不执行最终 XOR）。另提供带最终 XOR 的标准 CRC-16/X.25。
- 校验载荷及 `CRC_EXTRA`，要求输入恰为一帧，不支持尾随字节。
- 解析 13 字节签名尾：`link_id`、48 位小端 10 微秒时间戳、48 位截断 SHA-256。
- 按 `link_id` 独立维护单调时间戳；拒绝重放和早于历史的帧，拒绝超前本机时钟
  超过 `6,000,000` 刻度的帧。
- 拒绝未知 `incompat_flags`、未配置 `CRC_EXTRA` 的消息、强制签名消息的明文
  注入，以及跨 `link_id` 的签名复用（`link_id` 参与签名哈希）。
- 只有整帧 CRC、签名、时间窗和单调性全部通过后，才更新该 `link_id` 的历史
  时间戳。

## 构建

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

库目标为 `mavlink_guard`，公共头文件为
`include/mavlink_guard/mavlink_guard.hpp`。关闭测试可使用
`-DMAVLINK_GUARD_BUILD_TESTS=OFF`。

## 接入

`CRC_EXTRA` 来自具体 MAVLink 消息定义，本库不依赖生成的头文件，因此调用方需
按实际消息集注册：

```cpp
#include "mavlink_guard/mavlink_guard.hpp"

mavlink_guard::SecretKey key = /* 32 字节共享密钥 */;
mavlink_guard::Verifier verifier(key);

verifier.set_crc_extra(76, 152);     // COMMAND_LONG，示例值
verifier.require_signature(76);      // 该消息号禁止无签名明文帧

const auto result = verifier.verify(frame_data,
                                    frame_size,
                                    local_now_10us);
if (!result) {
    // result.status 给出拒绝原因；此时不得进入指令解包。
    return;
}

const auto& frame = result.frame;
// payload 位于 frame_data[frame.payload_offset]，
// 长度为 frame.payload_len，msgid 为 frame.msgid。
```

`local_now_10us` 是调用方的单调本地时钟，单位为 10 微秒，必须与发送端签名
时间戳来自同一时间基准。`verify_with_crc_extra()` 可为未注册的单条消息直接
提供期望的 `CRC_EXTRA`。`reset_link()` 和 `reset_link_state()` 用于在链路
重建后清理重放状态。

## 边界

- 输入必须是单帧且长度精确；网关应先切分字节流，再调用 `verify()`。
- `Verifier` 维护可变链路状态，不保证线程安全；应在单线程中调用，或由调用方
  加锁。
- 时间戳为 48 位，严格单调，不回绕。应在会话/链路重建时重置对应状态。
- 未列入 `require_signature()` 的消息允许合法未签名帧，因为无签名帧无法提供
  密码学重放保护；安全策略应覆盖所有可触发飞行指令的消息号。
