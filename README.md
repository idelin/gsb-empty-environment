# G.hn DLL Secure Frame Module

纯 C++17 标准库实现的嵌入式安全模块，面向 ITU-T G.9961（G.hn）DLL 宿主的
Domain Master / Endpoint 节点。模块不依赖 OpenSSL、Crypto++ 或系统加密库。

## 功能

- 内置 AES-128 分组加解密、SHA-256、HMAC-SHA-256、AES-128-CCM。
- 大端序安全帧头编解码：DOD、Source DID、Dest DID、EM、4 位 KID、
  保留位、48 位 FC 与 16 字节认证标签。
- 每个远端 Source DID 独立维护双槽 TEK：当前激活 KID + 预装下一代 KID。
- 收到首个通过认证、且通过抗重放检查的预装 KID 帧时，在互斥锁保护下原子
  提升下一代槽位，并擦除旧 KID 的密钥材料。
- 每个 `(Source DID, KID)` 维护独立的 64 槽滑动抗重放窗口。
- 拒绝跨 DOD 注入、错误 Dest DID、EM 降级、非零保留位、未知/已吊销 KID、
  认证标签错误、FC 回退超窗、重复 FC，以及 48 位 FC 耗尽后的继续发送。
- `SecurityNode` 的所有密钥、计数器与重放状态操作均由内部互斥锁串行化。

## 帧格式

受保护帧为 31 字节安全头后接 CCM 密文：

| 偏移 | 长度 | 字段 |
| ---: | ---: | --- |
| 0 | 4 | DOD，大端序 32 位 |
| 4 | 1 | Source DID |
| 5 | 1 | Dest DID |
| 6 | 2 | EM，大端序 16 位；安全帧只接受 `EncryptionMode::Encrypted` |
| 8 | 1 | 高 4 位 KID；低 4 位保留，接收时必须为 0 |
| 9 | 6 | FC，大端序 48 位 |
| 15 | 16 | AES-128-CCM 认证标签 |
| 31 | N | CCM 密文负载 |

13 字节 CCM Nonce：

```text
DOD(4) | Source DID(1) | FC(6) | EM(2)
```

9 字节 CCM AAD（绑定不可变头部字段）：

```text
DOD(4) | Source DID(1) | Dest DID(1) | EM(2) | KID/保留位(1)
```

CCM 使用 13 字节 Nonce，因此 `L = 2`，最大单帧负载为 65535 字节。默认认证
标签为 16 字节；底层 CCM API 也支持 RFC 3610 所需的 8 字节标签。

## 双槽 TEK 与轮换

发送端：

```cpp
node.installActiveTek(peer_did, 1, tek1);
node.preloadNextTek(peer_did, 2, tek2);

// 通知发送侧开始使用下一代 TEK
node.promoteNextForTransmit(peer_did);
auto tx = node.protect(peer_did, payload);   // KID=2, FC 从 0 开始
```

接收端无需显式提升：

```cpp
auto rx = node.unprotect(tx.frame);
// 若 tx 使用预装 KID 且标签、FC、DOD、EM 全部有效：
// rx.key_rotated == true，旧 KID 已吊销
```

认证失败的预装 KID 帧不会触发轮换；轮换也不会发生在重复或超窗 FC 上。

## 抗重放窗口

窗口状态按 `(Source DID, KID)` 隔离。`bitmap` 的 bit 0 对应当前最高 FC，
bit N 对应 `highest - N`。

- `FC > highest`：窗口前移，跳跃超过 64 时清空历史位。
- `FC <= highest`：距离 `< 64` 时检查并置位；已置位为重复帧。
- 距离 `>= 64`：`ReplayOutOfWindow`。
- 首次合法帧初始化窗口，此后回退与重复均被拒绝。

FC 达到 `0xFFFFFFFFFFFF` 时可发送该帧一次，随后该 TEK 记为耗尽，
后续 `protect` / `protectWithCounter` 返回 `CounterExhausted`。

## 主要 API

```cpp
#include "ghn/security.hpp"

using namespace ghn::security;

Key128 tek = /* 16 bytes */;
SecurityNode node(0x01020304, 0x11);
node.installActiveTek(0x22, 1, tek);

auto tx = node.protect(0x22, std::vector<Byte>{0x01, 0x02});
auto rx = node.unprotect(tx.frame);
```

底层接口包括：

- `aes128EncryptBlock` / `aes128DecryptBlock`
- `sha256` / `hmacSha256`
- `aes128CcmEncrypt` / `aes128CcmDecrypt`
- `encodeSecurityHeader` / `decodeSecurityHeader`
- `makeCcmNonce` / `makeCcmAad`
- `encryptFrame` / `decryptFrame`
- `deriveTek`（宿主侧 HMAC-SHA-256 KDF，不属于 G.hn AKM 替代品）

`Status` 可直接转换为日志文本：

```cpp
if (rx.status != Status::Ok) {
  log(statusToString(rx.status));
}
```

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

测试覆盖：

- AES-128 FIPS-197 分组向量
- SHA-256 与 RFC 4231 HMAC-SHA-256 向量
- RFC 3610 AES-CCM packet vector #1
- 16 字节标签 CCM 往返与密文篡改
- 大端序头部、Nonce、AAD 精确字节布局
- 双槽 TEK 平滑轮换、旧 KID 吊销与失败不轮换
- 乱序 FC、64 槽边界、重复帧、超窗回退、跨 Source DID 隔离
- 认证失败不推进重放窗口
- 跨 DOD、错误 Dest DID、EM 降级、非零保留位
- FC 最大值与发送端计数器耗尽

## 安全注意

- TEK 应通过 G.hn AKM 或宿主安全启动流程注入；本模块不实现 AKM。
- 同一 KID 下不得复用 FC；发送端显式计数器接口强制单调递增。
- 密钥擦除使用 `volatile` 写零，但嵌入式平台仍应结合编译器与内存模型评估。
- 本模块不提供侧信道加固（恒定时间 AES 表访问、DPA 防护等），高安全等级
  部署应使用硬件加密加速器或经过认证的密码实现。
