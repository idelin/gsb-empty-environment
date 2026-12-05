# J-PAKE over NIST P-256 (C++17)

本仓库提供可嵌入的 J-PAKE（RFC 8236 风格）双向认证密钥交换引擎，曲线为 NIST P-256
（`secp256r1`）。实现包含自有 256 位素域/标量运算、雅可比坐标点运算、SHA-256、
HMAC-SHA256、Schnorr 非交互式 ZKP、规范化二进制编解码、强状态机和双向密钥确认。

代码只依赖 C++17 标准库，不链接 OpenSSL、Boost 或其他第三方密码库。

## 目录

- `include/jpake/jpake.hpp`：宿主使用的 `Session`、消息结构和协议类型。
- `include/jpake/p256.hpp`：P-256 大数、曲线点和标量乘法接口。
- `include/jpake/sha256.hpp`：SHA-256 与 HMAC-SHA256。
- `include/jpake/codec.hpp`：4 字节大端长度前缀读写器。
- `src/`：上述模块实现。
- `tests/jpake_tests.cpp`：无外部测试框架的自包含测试套件。
- `examples/jpake_demo.cpp`：两个本地会话完成完整协商的最小示例。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
./build/jpake_demo
```

CMake 对库、测试和示例启用 `-Wall -Wextra -Wpedantic -Wshadow -Wconversion
-Wsign-conversion`。当前 macOS Apple Clang 21 下完整构建和测试均无告警；
默认 CMake/CTest 流程已在本环境验证。

## 宿主集成流程

```cpp
#include "jpake/jpake.hpp"

jpake::SessionConfig alice_config;
alice_config.local_id = "device-A";
alice_config.peer_id = "device-B";
alice_config.password = provisioning_password;
alice_config.role = jpake::Role::Initiator;

jpake::Session alice(std::move(alice_config));
jpake::Session bob = make_bob_config();  // local/peer IDs 反转，Role::Responder

jpake::Bytes a1 = alice.create_round1();
jpake::Bytes b1 = bob.create_round1();
alice.receive_round1(b1);
bob.receive_round1(a1);

jpake::Bytes a2 = alice.create_round2();
jpake::Bytes b2 = bob.create_round2();
alice.receive_round2(b2);
bob.receive_round2(a2);

jpake::Bytes ac = alice.create_confirmation();
jpake::Bytes bc = bob.create_confirmation();
alice.receive_confirmation(bc);
bob.receive_confirmation(ac);

const jpake::Sha256Digest session_key = alice.session_key();
```

每个 `Bytes` 都是可直接经近场链路传输的规范化二进制消息。宿主只需按顺序传递消息；
协议对象负责校验、状态推进、密钥派生和失败锁定。

## 二进制转录

- 所有长度字段均为 4 字节大端无符号整数。
- 曲线点固定为 65 字节非压缩编码：`0x04 || X(32) || Y(32)`。
- Round 1 每条记录为：
  `length-prefixed Gx`、`length-prefixed V`、`length-prefixed r(32)`；
  一条 Round 1 包含 `G1/G2` 两组，固定编码长度为 348 字节。
- Round 2 为 `length-prefixed A/B`、`length-prefixed V`、`length-prefixed r(32)`，
  固定编码长度为 174 字节。
- 确认消息为 `length-prefixed MacTag(32)`，固定编码长度为 36 字节。

Schnorr 挑战严格绑定基点、承诺点、公有点和身份：

```text
h = SHA256(len(G) || G || len(V) || V || len(X) || X || len(ID) || ID)
r = v - x*h mod n
```

Round 2 使用双方按规范计算的新生成元作为 Schnorr 基点：

```text
G_A = G1 + G3 + G4
G_B = G3 + G1 + G2
A   = (x2*s mod n) * G_A
B   = (x4*s mod n) * G_B
```

共享点与确认密钥按任务规范派生：

```text
K   = x2 * (B - (x2*s)*G4)   // Initiator
K   = x4 * (A - (x4*s)*G2)   // Responder
Key = SHA256(K.x)
Kc  = SHA256(Key || "JPAKE_KC")
MacTag = HMAC-SHA256(Kc, "KC_1_U" || ID_sender || ID_peer ||
                     G1 || G2 || G3 || G4)
```

## 安全不变量

- 所有接收点（`G1..G4`、`A/B`、ZKP 承诺 `V`）均检查长度、`0x04` 前缀、
  坐标范围、曲线方程和非无穷远。
- 显式拒绝导致 `G_A/G_B` 或共享点退化为无穷远的输入。P-256 余因子为 1，
  通过曲线方程和非无穷远检查即可排除低阶/无效曲线点。
- `local_id` 与 `peer_id` 必须不同；每个 Round 1/2 ZKP 的挑战都绑定对端真实 ID
  和对应基点，原样反射消息会因身份绑定失败而锁定。
- 口令经域分隔 SHA-256 和 `mod n` 规范化为 `[1,n-1]` 非零标量；零结果使用计数器
  域分隔重试。
- 状态严格按 `INIT -> ROUND1_SENT -> ROUND2_SENT -> KEY_DERIVED -> CONFIRMED`
  推进；未通过对方常量时间 HMAC 确认前，`session_key()` 抛出 `NotConfirmed`。
- ZKP、点编码/曲线、生成元退化或确认标签任一失败都会进入 `LOCKED`，擦除
  `x1/x2/x4`、口令标量、Round 2 掩码标量、`Key/Kc` 并拒绝后续操作。

## 测试覆盖

`jpake_tests` 使用自带轻量断言运行 11 组测试、94 项检查：

- SHA-256/HMAC-SHA256 标准向量。
- P-256 生成元、`n*G=O`、`(n-1)G=-G`、点加倍/加法和非法点拒绝。
- 正常 Initiator/Responder 双向协商、密钥一致和确认标签转录核对。
- 口令规范化确定性、范围和域分离。
- 错口令导致双向确认失败并锁定。
- 确认标签篡改失败。
- Round 1 ZKP 响应篡改、截断/尾随/空消息和点前缀篡改。
- Round 1 错误身份与自身消息反射阻断、相同 ID 拒绝。
- Round 2 错误基点、错误身份和正确基点错误身份的证明拦截。
- 构造合法曲线点使 `G_A=O` 的退化生成元注入被拒绝。
- 状态机顺序、未确认禁止导出密钥和 `abort()` 后锁定。

也可用 AddressSanitizer/UBSan 编译运行同一测试文件；当前验证通过。
