# SimulCrypt 安全网关库（C++17）

面向数字广播条件接收前端的 DVB SimulCrypt（ETSI TS 103 197）认证与状态机库。
纯 C++17 标准库实现（无第三方依赖），供传输会话层在 SCS ↔ ECMG 链路上
编解码 `0x03` 版本报文、校验扩展 HMAC-SHA256 认证 TLV，并强制执行双层
生命周期门禁、16 位 `CP_number` 模回绕防重放与规范 TLV 防走私。

## 安全不变量与实现对应

| 不变量 | 实现位置 | 单元测试 |
| --- | --- | --- |
| 大端帧头 `version=0x03` + `message_type(u16)` + `message_length(u16)`，变长 TLV（`parameter_type/parameter_length` 均 u16） | `include/simcrypt/protocol.hpp`、`src/protocol.cpp` | `wire_constants_and_tlv_parse`、`all_message_types_codec_roundtrip` |
| 双层生命周期：`ECM_stream_id` 必须依附已建 `ECM_channel_id`；未建通/已关闭收到 `CW_provision` 一律拒收；通道关闭级联销毁全部流并清零 CW | `src/gateway.cpp`（`handleStreamSetup/handleCwProvision/handleChannelClose/cascadeCloseChannel`）、`include/simcrypt/gateway.hpp` | `lifecycle_happy_path_and_cw_zeroing`、`gate_requires_channel_and_stream`、`channel_close_cascade_zeroes_all_streams` |
| 16 位 `CP_number` 按 `(channel,stream)` 跟踪模回绕窗口（`0xFFFF→0x0000`），拦截重复/旧周期/超窗跳跃；`CP_CW_combination` 数与 `CW_per_msg` 一致 | `include/simcrypt/cp_window.hpp`、`handleCwProvision` | `cp_window_unit_wrap`、`cp_wrap_replay_blocking`、`cw_count_and_sequence_policy` |
| 规范 TLV 防走私：总长与子 TLV 累加不符、尾随冗余、关键参数重复遮蔽、零长 CW 全部拒绝 | `parseFrame`（严格遍历）、`requireUniqueU16`、`handleCwProvision` | `canonical_length_and_zero_cw`、`duplicate_tlv_smuggling_blocked` |
| 常量时间认证：自实现 HMAC-SHA256 覆盖报文头与全部规范 TLV 字节（认证 TLV 自身除外），常量时间比较；失败即丢弃且不推进 CP | `src/sha256.cpp`、`src/hmac.cpp`、`verifyAuthentication` | `sha256_hmac_known_answers`（含 RFC 4231 向量）、`auth_failure_does_not_advance_cp`、`auth_optional_mode` |
| CW 内存清零：`SecureBuffer` 显式/析构清零，关闭通道/流时对保留的 CW 租约执行 `wipe()` | `include/simcrypt/secure_buffer.hpp`、`wipeStreamCws` | 上述清零用例通过共享租约断言底层字节全零 |

## 线协议约定

- 帧头 5 字节，全部多字节整数大端：
  `protocol_version(u8)=0x03`、`message_type(u16)`、`message_length(u16)`。
  `message_length` 为**整帧字节数（含 5 字节帧头）**，与 Wireshark/TSDuck/
  主流 SimulCrypt 实现一致。
- TLV：`parameter_type(u16)`、`parameter_length(u16)`、`value(length)`；
  报文体必须恰好是若干 TLV 的连续拼接，不允许越界或尾随字节。
- ECMG⇔SCS 常用标签（TS 103 197 注册表，与真实 `CW_provision` 抓包一致）：
  `CW_per_msg=0x000B`(u8)、`access_criteria=0x000D`、
  `ECM_channel_id=0x000E`(u16)、`ECM_stream_id=0x000F`(u16)、
  `ECM_channel_status=0x0010`、`ECM_stream_status=0x0011`、
  `CP_number=0x0012`(u16)、`CP_CW_combination=0x0014`
  （值 = `CP_number(u16) + CW`，可重复）、`ECM_datagram=0x0015`。
- 消息类型：通道层 `channel_setup=0x0001` 及其 response `0x0002`、
  `channel_test=0x0003/0x0004`、`channel_status=0x0005/0x0006`、
  `channel_close=0x0007/0x0008`；流层 `stream_setup=0x0011/0x0012`、
  `stream_status=0x0013/0x0014`、`stream_close=0x0015/0x0016`；
  控制字层 `CW_provision=0x0021`、`ECM_response=0x0022`。
- 扩展认证 TLV（本网关私有扩展，标签 `0xFF01`，长度 32）：
  `HMAC_SHA256(key, header[0..5] || 除认证 TLV 外的全部规范 TLV 原始字节)`。
  构建器 `FrameBuilder::buildSigned(key)` 自动把认证 TLV 追加在末尾；
  校验端允许认证 TLV 位于任意位置并按原始 TLV 区间重建签名数据。

## 目录结构

```
include/simcrypt/
  byte_io.hpp        大端读写 / Bytes 别名
  secure_buffer.hpp  可清零 CW 缓冲（共享租约）
  sha256.hpp          自实现 SHA-256（FIPS 180-4）
  hmac.hpp            HMAC-SHA256 与常量时间比较
  protocol.hpp        常量注册表、严格 TLV/报文解析、FrameBuilder、消息工厂
  cp_window.hpp       CP_number 模回绕回放窗口（位图 + 环形有符号距离）
  gateway.hpp         SecureGateway 状态机、配置与裁决结果
src/
  sha256.cpp hmac.cpp protocol.cpp gateway.cpp
tests/test_simcrypt.cpp  自带微型测试框架的 14 组用例（260+ 断言）
examples/gateway_demo.cpp 传输会话层嵌入演示（CTest 冒烟）
CMakeLists.txt          静态库 + 单测 + ASan/UBSan 单测 + 示例 + CTest
```

## 构建与测试

需要 C++17 编译器与 CMake ≥ 3.16（无网络/第三方依赖）。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
```

也可直接运行测试/演示：

```bash
./build/simcrypt_tests          # 全部单元断言
./build/simcrypt_demo           # 端到端生命周期 + 重放/篡改/清零演示
./build/simcrypt_tests_asan     # AddressSanitizer + UndefinedBehaviorSanitizer 版本
```

不使用 CMake 时的直接编译：

```bash
clang++ -std=c++17 -Wall -Wextra -Iinclude \
  examples/gateway_demo.cpp src/sha256.cpp src/hmac.cpp \
  src/protocol.cpp src/gateway.cpp -o gateway_demo
```

## 嵌入用法（传输会话层）

```cpp
#include "simcrypt/gateway.hpp"
using namespace simcrypt;

GatewayConfig cfg;
cfg.hmac_key = shared_secret;      // 与对端约定的 HMAC 密钥
cfg.auth_mode = AuthMode::Required;
cfg.cp_window = 32;               // CP 回绕窗口（1..64）
SecureGateway gateway(cfg);       // 一个 TCP 会话一个实例，串行调用

// 接收循环：先用 probeFrameLength() 按 5 字节头切出完整帧，再：
GatewayResult result = gateway.process(frame_bytes);
if (!result.accepted()) {
    log_security_event(result.reason, result.detail);  // 失败即丢弃，无状态推进
    continue;
}
if (!result.response_frame.empty()) {
    send_to_peer(result.response_frame);                // setup/test/status/close 应答
}
for (const CwDelivery& cw : result.cw_deliveries) {
    program_scrambler(cw.cp, cw.cw->data(), cw.cw->size()); //  validated CW
}
if (!result.ecm_datagram.empty()) {
    inject_ecm(result.ecm_datagram);                   // ECM_response
}
```

传输断开时调用 `gateway.closeChannel(channel_id)` / `closeStream(ch, st)`
可触发与收到 `close` 报文相同的级联销毁与 CW 清零；`gateway.reset()` 清空整个会话。

## 状态机语义要点

- 通道：`不存在 --channel_setup(认证+规范)--> Active --channel_close--> 已关闭墓碑`；
  对 Active 通道重复 `channel_setup` 以 `ChannelAlreadyExists` 拒绝。
- 流：`Active 通道 --stream_setup--> Stream(含独立 CP 窗口) --stream_close--> 关闭墓碑`；
  流的所有控制字层消息都校验通道与流存在；关闭后同 ID 可重新 `stream_setup`。
- CP 窗口对候选 CP 做**非变更式**评估：首帧 `First` 直接建立基线；
  前向距离 `1..W` 为 `New` 并提交；距离 0 为重复；环后向 `≤W` 查回放位图
  判定 `Duplicate/Stale`；前向跳跃 `>W` 为 `Jump`；更远为 `Stale`。
  任何拒绝路径（含认证失败、TLV 非法、CW 计数不符）都不调用 `commit`，
  因此 `CP_number` 不会被失败报文推进。
- `CW_per_msg` 与 `CP_CW_combination` 数量严格相等；默认还校验载体 CP 从
  `CP_number` 起逐 +1（当前周期 + 下一周期），可用配置关闭；
  `expected_cw_length` 可固定为 8（CSA）或 16（CSA3/AES），0 表示仅要求非空。

## 设计约束

- 库本身不实现 CSA 加解密与 ECM 加密生成，只负责 SimulCrypt 信令的
  编解码、认证、门禁与 CW 安全保管；CW/ECM 载荷对库是不透明字节。
- `SecureGateway` 非线程安全；一个传输会话对应一个实例，由会话线程串行调用，
  或由外层加锁。
- 所有报文长度字段为 u16，单帧上限 65535 字节；超长 TLV 在解析期拒绝。
