# RIPv2 RFC 4822 密钥化认证与防重放组件

纯 C++17 标准库实现的可嵌入组件，面向 RIPv2 更新报文的 RFC 4822 密钥化摘要认证、
多密钥窗口轮换和按邻居隔离的序列号防重放状态机。组件不依赖 OpenSSL、Boost 或第三方
测试框架；SHA-256 与 HMAC-SHA-256 均为内置实现。

## 线格式

组件按大端序处理以下结构：

- 4 字节 RIPv2 报头：`command`、`version=2`、保留字段必须为 `0`。
- 首项为 20 字节认证描述符：
  - `Address Family = 0xFFFF`
  - `Authentication Type = 0x0003`
  - 偏移 4：`RIPv2 Packet Length`，即从 RIPv2 报头开始到常规 RIPv2 主体结束的长度，
    不含认证 trailer。
  - 偏移 6：`Key ID`
  - 偏移 7：`Auth Data Len`，HMAC-SHA-256 固定为 `32`
  - 偏移 8：32 位大端 `Sequence Number`
  - 偏移 12–19：保留字节，必须为 `0`
- 描述符之后是若干 20 字节路由表项；`RIPv2 Packet Length` 必须满足
  `(length - 4) % 20 == 0`。
- 报文尾部认证 trailer 以 `0xFFFF / 0x0001` 摘要项标记开始，随后是 32 字节
  HMAC-SHA-256 摘要。合法帧总长度必须严格等于：

```text
RIPv2 Packet Length + 4（摘要项标记） + Auth Data Len
```

RFC 4822 的 Apad 为 `0x878FE1F3` 重复 8 次，共 32 字节。签名时构造：

```text
signed_material =
    常规 RIPv2 主体（RIPv2 Packet Length 字节）
    || 0xFFFF 0x0001
    || Apad[32]

auth_data = HMAC-SHA-256(key, signed_material)
```

验签时使用相同的 Apad 占位材料重新计算，并以常数时间比较摘要。接收报文中的实际摘要
不会直接作为 HMAC 输入；它对应被 Apad 占位的 Authentication Data 字段。

## 安全状态机

- `KeyRing` 按接口名和 `Key ID` 管理密钥；每个 `KeyRecord` 包含
  `accept_start_seconds` 与 `accept_end_seconds` 闭区间窗口。
- 多密钥窗口可以重叠，例如旧密钥 `[0,100]`、新密钥 `[50,150]`；重叠期内两个 Key ID
  均可验证，从而支持平滑轮换。
- `ReplayStateMachine` 按 `(接口名, 邻居 IPv4 源地址)` 独立保存最近序列号和时间戳。
- 首次见到的邻居建立基线，接受其首个已通过密码学验证的序列号。
- 活跃邻居要求序列号严格大于上次值；相同序列号判为重放，更小值判为回退。
- 正确处理 `0xFFFFFFFF -> 0x00000000` 的 32 位回绕。
- 超过 `silence_timeout_seconds` 后按 RFC 4822 边界处理：默认接受序列号 `0` 或大于
  上次值的报文；也可启用 `reset_after_timeout`，将长期静默后的首个报文作为新基线。
- 只有 HMAC、密钥窗口和结构校验全部通过后，才更新序列号状态，避免未认证报文污染状态。

组件明确拒绝：

- `Authentication Type = 0x0002` 的明文口令降级；
- 首项不是 `0xFFFF` 认证描述符的未签名/剥离认证报文；
- 未知 Key ID 或不在 `AcceptStart/AcceptEnd` 窗口内的密钥；
- HMAC 不匹配、路由或序列号被篡改；
- `RIPv2 Packet Length` 与实际载荷错位、长度非 20 字节对齐、摘要长度错误；
- trailer 标记错误、保留位非零、摘要后夹带额外字节或常规路由数组中出现嵌套 `0xFFFF` 项；
- 序列号重复、回退以及长期静默边界之外的非法低序列号。

## 构建与测试

```bash
cmake -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

测试可执行文件也可直接运行：

```bash
./build/ripv2_auth_tests
```

对抗性测试覆盖 SHA-256/HMAC 标准向量、独立计算的 RFC 4822 Apad 摘要向量、
多密钥重叠窗口切换、源地址与接口隔离、重复重放、序列号回退、uint32 回绕、长期静默
重启、明文阻断、认证项剥离、长度篡改、尾部追加路由、标记篡改和签名篡改。

## 嵌入示例

```cpp
#include "ripv2_auth/ripv2_auth.hpp"

using namespace ripauth;

KeyRecord key;
key.key_id = 1;
key.secret.assign(secret_bytes.begin(), secret_bytes.end());
key.accept_start_seconds = 1730000000;
key.accept_end_seconds = 1730003600;

KeyRing key_ring;
key_ring.add_key("eth0", key);

RipAuthService service(std::move(key_ring));

VerificationOptions options;
options.now_seconds = std::time(nullptr);
options.replay_policy.silence_timeout_seconds = 300;

Ipv4Address source = Ipv4Address::parse("192.0.2.1");
VerificationResult result =
    service.verify_frame("eth0", source, received_udp_payload, options);

if (!result.ok()) {
    // frame_status_name(result.status) 与 result.message 可用于安全日志。
    return;
}

// result.frame.routes 是已完成结构解析和认证的路由表项。
```

发送侧可使用 `build_authenticated_frame(key, sequence, routes)` 生成线帧，或通过
`RipAuthService::sign_frame(interface, key_id, sequence, routes)` 从密钥环签名。
守护进程应使用单调推进的序列号，并在密钥轮换前避免序列号耗尽。

## CMake 集成

```cmake
add_subdirectory(path/to/ripv2-auth)
target_link_libraries(rip_daemon PRIVATE ripv2_auth)
```

`ripv2_auth` 是静态库，PUBLIC 头文件目录为 `include/`，要求 C++17。
