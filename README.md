# rail50159 — EN 50159 Category 3 安全传输校验库

面向轨道交通联锁通信宿主的可嵌入 C++17 库。库只依赖 C++ 标准库，不发起网络访问；宿主负责收发 UDP/TCP 数据报、提供密钥、时钟与随机数源，库负责帧编解码、密码学校验和接收状态机。

实现目标对应 EN 50159 开放传输网络（Category 3）中使用的帧完整性、源宿认证、序列号保护与时序防护要求。

## 能力清单

- 内置 SHA-256 与 HMAC-SHA-256，认证标签使用恒定时间比较。
- 内置 CRC-32/ISO-HDLC 32 位多项式安全码（正规多项式 `0x04C11DB7`，反射多项式 `0xEDB88320`）。
- 固定 90 字节安全帧头，显式解析：
  - 发送方/接收方 ETCS_ID（`uint32_t`）
  - 连接实例号
  - 32 位报文序列号
  - 发送方本地时间戳与回显时间戳（微秒）
  - 握手/关闭随机数
  - CRC-32 与 32 字节 HMAC-SHA-256 标签
- 双向通道状态机：`Idle → Handshaking → Connected → Closing → Closed`。
- 三方握手核验发起方随机数回显和响应方随机数回显；关闭流程核验 CloseAck 中的关闭随机数。
- 每个接收方向维护默认 64 项滑动窗口，内部扩展为 64 位序号，正确处理 `0xFFFFFFFF → 0` 前向回绕，并拒绝旧周期序号复用。
- `T_max` 同时检查帧时间戳年龄和回显时间戳计算出的往返时间；未知回显时间戳按反射/异常注入处理。
- 严格区分并拒绝：
  - CRC 正确但认证套件降级为 `Crc32` 的伪造帧；
  - HMAC 标签错误、CRC 错误、密钥错误和帧篡改；
  - 序列号重放、窗口内重复、窗口外超前和回绕复用；
  - 超时延滞报文与 RTT 超阈值报文；
  - 发送方为本端的反射回路帧；
  - ETCS_ID 不匹配的跨通道身份伪造；
  - 连接实例不一致；
  - 握手随机数和关闭确认随机数不匹配；
  - 已关闭通道上的后续帧。

## 目录结构

```text
include/rail50159.hpp              # 伞接头文件
include/rail50159/                 # 公共头文件
src/                               # SHA-256、HMAC、CRC、协议和状态机实现
tests/                             # 无第三方依赖的注册式单元测试
examples/basic_channel.cpp         # 内存双端握手、数据、ACK、关闭示例
CMakeLists.txt                     # 静态库、测试、示例和安装规则
```

## 构建与测试

要求 CMake ≥ 3.16 和支持 C++17 的编译器。

```bash
cmake -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure
./build/rail50159_basic_example
```

仅构建库：

```bash
cmake -S . -B build -DRAIL50159_BUILD_TESTS=OFF -DRAIL50159_BUILD_EXAMPLES=OFF
cmake --build build
```

安装：

```bash
cmake --install build --prefix /path/to/install
```

## 宿主集成方式

库是“离线校验引擎”，典型数据流如下：

1. 两端配置相同的预共享密钥、各自的本地/对端 ETCS_ID、`T_max` 和可选时钟/随机数源。
2. 发起方调用 `startHandshake()` 生成 Hello，并把字节发送给响应方。
3. 响应方调用 `receive()`；成功后读取 `ReceiveResult.reply` 回送 HelloAck。
4. 发起方处理 HelloAck 后得到 HandshakeConfirm，再交给响应方完成握手。
5. 连接建立后，`sendData()` 生成受保护数据帧；接收方 `receive()` 校验并返回载荷与自动 ACK。
6. `requestClose()` 发起关闭；对端返回 CloseAck；发起方验证关闭随机数后进入 `Closed`。

最小示例：

```cpp
#include "rail50159.hpp"

using namespace rail50159;

ChannelConfig makeConfig(uint32_t local_id, uint32_t peer_id) {
    ChannelConfig config;
    config.local_etcs_id = local_id;
    config.peer_etcs_id = peer_id;
    config.pre_shared_key = bytesFromString("provisioned-32-byte-secret-key!!");
    config.t_max_us = 5'000'000;  // 5 s
    return config;
}

SecureChannel client(makeConfig(1001, 1002));
SecureChannel server(makeConfig(1002, 1001));

Bytes hello = client.startHandshake();
ReceiveResult server_hello = server.receive(hello);
if (!server_hello.ok()) { /* 丢弃并记录 server_hello.code */ }

ReceiveResult client_confirm = client.receive(server_hello.reply);
ReceiveResult server_ready = server.receive(client_confirm.reply);

Bytes frame = client.sendData(bytesFromString("interlocking command"));
ReceiveResult incoming = server.receive(frame);
if (incoming.ok() && incoming.data_accepted) {
    // incoming.payload 是已通过完整性、认证、序号和时序检查的报文。
}
if (incoming.has_reply) {
    client.receive(incoming.reply);  // 发送 ACK 回客户端
}
```

测试中可注入 `FakeClock` 和 `CounterNonceSource`，因此超时、RTT 和随机数场景都是确定性的。

## 线协议布局

所有多字节整数均为小端。帧由 90 字节固定头和任意长度载荷组成。

| 偏移 | 长度 | 字段 |
|---:|---:|---|
| 0 | 4 | Magic，字节为 `EN50`（`0x30354E45`） |
| 4 | 1 | 版本，当前为 1 |
| 5 | 1 | `FrameType` |
| 6 | 2 | 固定头长度，当前为 90 |
| 8 | 2 | 标志位 |
| 10 | 1 | 认证套件：`2 = HMAC-SHA-256`，`1 = CRC-32`，`0 = None` |
| 11 | 3 | 保留零 |
| 14 | 4 | 发送方 ETCS_ID |
| 18 | 4 | 接收方 ETCS_ID |
| 22 | 4 | 连接实例号 |
| 26 | 4 | 32 位报文序列号 |
| 30 | 8 | 发送方本地时间戳（微秒） |
| 38 | 8 | 回显时间戳（微秒） |
| 46 | 8 | 握手/关闭随机数 |
| 54 | 4 | CRC-32 安全码，覆盖偏移 0..53 与载荷 |
| 58 | 32 | HMAC-SHA-256 标签，覆盖偏移 0..57（含 CRC）与载荷 |
| 90 | N | 载荷 |

`SecureChannel` 只接受 `AuthSuite::HmacSha256`。`FrameCodec::encodeCrcOnly()` 仅用于负向测试和降级诊断；任何 CRC-only 帧都会返回 `ErrorCode::DowngradeRejected`。

## 安全校验映射

| 威胁 | 库内机制 | 失败码 |
|---|---|---|
| 比特翻转/截断 | CRC-32、长度与魔数检查、HMAC | `CrcMismatch`、`FrameTooShort`、`MacMismatch` |
| 未授权源/伪造宿方 | HMAC 覆盖 ETCS_ID、连接号和全部头字段 | `MacMismatch`、`SenderIdMismatch`、`ReceiverIdMismatch` |
| 跨通道重放身份 | 通道四元组 `(local ETCS_ID, peer ETCS_ID, connection instance, key)` | `SenderIdMismatch`、`ConnectionMismatch` |
| 普通重放/乱序重复 | 32 位序号滑动窗口与位图 | `SequenceReplay`、`SequenceDuplicate`、`SequenceWindowOverflow` |
| 序号回绕复用 | 64 位扩展序号与模 `2^32` 差分 | `SequenceReplay` |
| 超时延迟注入 | 本地时间戳年龄检查，阈值 `T_max` | `TimestampExpired`、`FutureTimestamp` |
| 反射回路 | 入帧发送方等于本端 ID 即判定反射；回显时间戳必须属于本端已发时间戳 | `ReflectionDetected`、`EchoTimestampUnknown`、`RttExceeded` |
| 握手随机数攻击 | Hello/HelloAck/Confirm 双向 nonce 回显 | `HandshakeNonceMismatch`、`HandshakeStateInvalid` |
| 关闭状态伪造 | CloseAck 必须回显 CloseRequest nonce，且仅在 `Closing` 状态接受 | `CloseNonceMismatch`、`CloseStateInvalid`、`ChannelClosed` |
| 密码学降级 | 强制 HMAC 套件，CRC-only 直接拒绝 | `DowngradeRejected` |

## 测试覆盖

当前单元测试共 22 个，包括：

- SHA-256 标准向量与 CRC-32 标准校验值 `0xCBF43926`。
- RFC 4231 HMAC-SHA-256 向量和恒定时间验签。
- 帧头全字段往返、短帧、坏魔数、坏标签、错密钥。
- CRC-only 降级帧拒绝。
- 序号窗口顺序接收、乱序、重复、窗口外超前和 `UINT32_MAX → 0` 回绕复用。
- `T_max` 年龄、RTT、未来时间和未知回显检查。
- 双向数据/ACK 往返。
- 重放帧阻断。
- 乱序窗口帧接受及重复阻断。
- 超时陈旧报文剔除。
- RTT 超阈值拒绝。
- 反射帧、跨发送方/接收方/连接实例伪造。
- 握手 nonce 不匹配。
- 关闭 nonce 校验、关闭确认状态和关闭后帧拒绝。

## 部署注意

- 预共享密钥应由宿主密钥管理体系安全注入；默认构造不提供硬编码生产密钥。
- `T_max` 应结合网络最坏延迟、对端处理时间和时钟偏差配置；库使用微秒整数，避免浮点不确定性。
- 生产环境应使用系统 `SteadyClock` 或硬件可信时间源；测试使用 `FakeClock`。
- 库不实现密钥协商、证书管理或网络重传；这些可由宿主或上层协议提供。
- 每个 `SecureChannel` 实例对应一条逻辑连接，不保证多线程并发访问；宿主应在单一接收循环中串行调用，或在外部加锁。
