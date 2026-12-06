# GSB-Auth — 车联网网关 C++17 双向认证库

仅依赖 C++17 标准库的嵌入式认证库，面向车联网域控制器网关通信层。协议形态依据
ISO/IEC 11770-2 Mechanism 6（对称共享密钥下的三步双向挑战响应 + 双方随机种子贡献的
会话密钥建立 + 密钥确认），并按任务要求做了强绑定与攻击阻断。

密码学原语全部自研：SHA-256/HMAC-SHA256（FIPS 180-4 / RFC 2104）、
AES-128（FIPS 197，S 盒由 GF(2⁸) 数学生成）、AES-128-GCM（SP 800-38D，
含 GHASH）、HKDF-SHA256（RFC 5869）。无 OpenSSL/mbedTLS 等第三方依赖。

## 能力清单

- 三阶段认证帧：`Init`（步1，发起方→响应方）、`Respond`（步2，响应方→发起方）、
  `Confirm`（步3，发起方→响应方）。
- 两种线编码：严格定长帧（固定 48 字节实体标识域；步1 为 148B，步2/3 为 266B）与
  TLV 帧（tag + u16 长度 + value），共用同一 `AuthFrame` 模型。
- 帧字段：发起方/响应方实体标识（UTF-8 校验 + NUL 填充严格检查）、16 字节高熵随机
  挑战 `rA/rB`、毫秒时间戳、方向域分离标签、GCM 密文块与 16 字节密钥确认标签。
- 步2/步3 的 AEAD 关联数据（AAD）覆盖协议版本、阶段、方向、时间戳、双方标识与双边
  随机数；GCM 密文载荷内再携带方向标志、目标实体标识、`rA/rB` 回显与确认标签，
  形成“AAD + 密文载荷”双重绑定。
- 基于 SHA-256 HKDF 的会话密钥派生：salt=`rA||rB`（双方贡献种子），按方向
  （R2I/I2R）派生独立的 AES-128 密钥、HMAC 确认密钥与 12 字节 GCM IV，
  另导出 32 字节主会话密钥；双方计算结果逐字节一致。
- 状态机严格阻断：反射攻击（自身发出帧的 SHA-256 字节台账 + 阶段/方向语义识别）、
  实体标识置换/未知密钥共享（头字段与加密载荷 `target_id` 双重校验 + 密钥绑定）、
  过期/未来时间戳、重复随机数（带 TTL 的 nonce 缓存）、跨会话旧随机数重放、
  截断/长度越界/非法 TLV/非规范填充/错误魔数/版本异常帧。
- 密钥确认失败即回滚：清除 pending 与会话密钥，状态进入 `Failed`；`reset()` 后可
  建立新会话（重放/反射缓存作为安全状态跨 reset 保留）。
- 可注入 `IRng`/`IClock`：测试使用 `DeterministicRng`/`FakeClock`，生产默认
  `std::random_device` + 系统时钟；嵌入式可接入硬件 RNG 与 RTC/单调时钟。

## 目录结构

```
include/gsb/auth/   公共头文件（伞头 gsb_auth.hpp）
src/                实现：sha256/aes128/gcm/kdf/frames/replay_cache/rng_clock/auth_state/bytes/error
tests/              零依赖测试运行器与 test_crypto / test_frames / test_auth
examples/           handshake_demo.cpp 进程内双端握手演示（CTest: demo_handshake）
tools/              可选跨实现互操作工具（C++ 向量发射器 + Node 校验，不参与 CMake）
docs/PROTOCOL.md    线格式、密钥派生与安全设计的完整说明
CMakeLists.txt      静态库 gsb_auth + 3 个测试 + demo，注册 CTest
Makefile            可选封装：make test / make demo
```

## 构建与测试

需要 C++17 编译器（Apple Clang / GCC / Clang）与 CMake ≥ 3.16。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

或 `make test`（可用 `make test BUILD_DIR=<dir>` 指定构建目录）。

在 macOS Command Line Tools 环境下，若 `/usr/bin/ar` 是未配置开发者目录而失效的
xcode-select 垫片，`CMakeLists.txt` 会在 `xcode-select -p` 失败且
`/Library/Developer/CommandLineTools/usr/bin/ar` 存在时自动回退到 CLT 归档器。

验证结果：

- `test_crypto` 157 项断言：SHA-256/HMAC-SHA256、AES-128 FIPS-197 向量、
  AES-128-GCM 的 NIST 与 Node crypto 独立向量、HKDF RFC 5869 全部通过。
- `test_frames` 122 项断言：两种编码三阶段往返，以及截断、填充、TLV 越界/重复/未知
  标签、魔数/版本/阶段异常、跨编码误喂等拒绝路径。
- `test_auth` 279 项断言：Fixed/TLV 双矩阵覆盖正常双向认证、反射拦截（自身步2/步3/
  步1 回灌与跨会话陈旧块）、标识置换与加密载荷目标篡改、跨密钥未知密钥共享、
  过期/未来时间戳、重复 nonce、旧会话随机数重放、确认失败回滚与恢复、异常帧。
- Release 下 `-Wall -Wextra -Wpedantic -Wshadow -Werror` 零警告；
  ASan+UBSan 全量测试无任何报告；库源码可在 `-fno-exceptions -fno-rtti` 下编译。
- `tools/interop_verify.js` 用 Node 内置 crypto 独立复算 HKDF/AAD、解开 C++ 的
  GCM 块并校验确认标签，输出 `INTEROP OK`。

## 快速使用

```cpp
#include "gsb/auth/gsb_auth.hpp"
using namespace gsb::auth;

PeerConfig alice_cfg;
alice_cfg.local_id   = "GW-G01";                          // 本网关标识
alice_cfg.peer_id    = "DCU-B02";                         // 对端域控标识
alice_cfg.shared_key = hexToBytes("00112233445566778899aabbccddeeff");
alice_cfg.codec      = FrameCodec::Tlv;                   // 或 FrameCodec::Fixed

PeerConfig bob_cfg = alice_cfg;
bob_cfg.local_id = "DCU-B02";
bob_cfg.peer_id  = "GW-G01";

AuthPeer alice(alice_cfg, PeerRole::Initiator);
AuthPeer bob(bob_cfg, PeerRole::Responder);

Bytes f1 = alice.startInit().take();            // 步1 发给 Bob
Bytes f2 = bob.handleFrame(f1).take();          // 步2 回给 Alice
Bytes f3 = alice.handleFrame(f2).take();         // 步3 发给 Bob（Alice 已认证 Bob）
auto done = bob.handleFrame(f3);                // Bob 完成认证，返回空帧

if (alice.established() && bob.established()) {
    const SessionInfo* session = alice.session();  // 与 bob.session() 逐字节一致
    // 使用 session->session_key 或 direction keys 保护后续业务报文
}
```

所有协议失败均以 `AuthError` + `Result<T>` 返回，库内部不依赖异常做控制流。
失败后 `state() == PeerState::Failed`；调用 `reset()` 可开启新会话。

## 部署注意

库负责协议与密码学机制；实际部署还需：带外安全预置并轮换每对实体的独立共享密钥、
保证时间窗口所需的时钟同步、在承载层（CAN 网关转发、SOME/IP、TCP/UDP 等）上可靠
传递帧字节，并按整车安全流程管理密钥与标识。完整线格式与攻防论证见
`docs/PROTOCOL.md`。
