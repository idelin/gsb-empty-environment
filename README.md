宽带无线接入标准 IEEE 802.16e（WiMAX）第 7 章定义的 `PKMv2` 安全子层在终端（`MS`）与基站（`BS`）之间通过 `SA-TEK-Challenge`、`SA-TEK-Request` 与 `SA-TEK-Response` 三步握手建立安全关联（`SAID`），随后按 2 位 `EKS` 维护双槽 `TEK` 奇偶重叠生命周期，并在数据面以每条 `SAID` 独立的 32 位 `AES-CCM` 分组序号（`PN`）抵御空口重放与套件降级。使用纯 C++17 标准库构建可嵌入 WiMAX MAC 安全子层的 `PKMv2` 状态机与密钥隔离引擎，由控制面消息分发器与数据面加解密管线调用，重点实现绑定 `AKID`/`BS_Random`/`MS_Random` 与加密套件的常量时间 `CMAC` 校验、严格三步握手与 `Key-Request`/`Key-Reply` 轮换跃迁、双 `EKS` 槽位平滑切换与过期槽位销毁，以及 `PN` 滑动窗防重放与耗尽前强制重协商锁止。若遇到未完成握手即下发 `TEK`、篡改套件或随机数、重放历史 `PN` 或复活已吊销 `EKS` 槽位，引擎须原子丢弃该帧且不污染既有 `AK`/`TEK` 与窗口状态。

## 实现概览

本仓库提供无第三方依赖的 C++17 静态库 `pkmv2`，包含：

- 纯软件 AES-128、RFC 4493 AES-CMAC 与 AES-128-CCM（16 字节标签、4 字节长度域、11 字节 Nonce）。
- 规范化控制消息编解码；CMAC 输入绑定消息类型、`SAID`、`AKID`、`BS_Random`、`MS_Random`、加密套件、`EKS`、序列号和 TEK 投递字段。
- `Pkmv2Engine` 管理 MS/BS 角色、严格三步握手、`Key-Request`/`Key-Reply` 轮换、双 EKS 槽位、重叠期、过期清零和显式吊销。
- `ControlDispatcher` 接收线路字节并返回应答字节；`DataPipeline` 调用引擎完成 CCM 保护/验证与 PN 窗口提交。
- 每个 `SAID` 拥有独立状态；TEK 位于 `EKS & 1` 的两个槽位中，并保留完整 2 位 EKS 代际和 retired/revoked 标记。
- PN 按 IEEE 802.16e 语义在 SA 建立和新 TEK 安装时从 1 开始；上行线路 PN 异或 `0x80000000`，默认在 `0x7FFFFF00` 进入耗尽锁，测试可配置更小阈值。
- 重放窗口默认 64 位；只有 CCM 认证成功后才提交 PN。任何控制校验或数据认证失败都在状态提交前返回错误。

公共入口为 `include/pkmv2/pkmv2.hpp`，也可单独包含 `engine.hpp`、`messages.hpp`、`ccm.hpp`、`cmac.hpp` 与 `window.hpp`。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/pkmv2_demo
```

如果默认 `clang++` 是未配置开发者目录的 Xcode 占位程序，可显式指定：

```sh
cmake -S . -B build \
  -DCMAKE_CXX_COMPILER=/Library/Developer/CommandLineTools/usr/bin/clang++
cmake --build build -j
ctest --test-dir build --output-on-failure
```

`tests/test_pkmv2.cpp` 覆盖 AES/CMAC 已知向量、CCM 往返与篡改、滑动窗、完整握手、控制字段篡改、乱序/未完成握手、Key 轮换、重叠过期销毁、吊销 EKS 拒绝复活、PN 耗尽锁和轮换重置、线路分发器及端到端管线。测试已在 `-Wall -Wextra -Wpedantic -Werror` 以及 ASan/UBSan 下通过；CCM 输出另经 Node/OpenSSL AES-128-CCM 交叉解密验证。

## 集成示例

```cpp
#include "pkmv2/pkmv2.hpp"

using namespace pkmv2;

EngineConfig msConfig;
msConfig.role = Role::Ms;
msConfig.akId = makeBytes("AKID-0001");
msConfig.ak = /* 16 字节 AK */ {};
msConfig.clock = std::make_shared<ManualClock>(0);
msConfig.random = std::make_shared<DeterministicRandom>(1);

EngineConfig bsConfig = msConfig;
bsConfig.role = Role::Bs;
bsConfig.random = std::make_shared<DeterministicRandom>(2);

Pkmv2Engine ms(msConfig);
Pkmv2Engine bs(bsConfig);

ControlMessage challenge;
bs.startChallenge(0x0101, challenge);

std::optional<ControlMessage> reply;
ms.handleControl(challenge, reply);
ControlMessage request = *reply;

bs.handleControl(request, reply);
ControlMessage response = *reply;
ms.handleControl(response, reply);

DataFrame frame;
frame.said = 0x0101;
frame.eks = 0;
frame.direction = Direction::Uplink;
frame.macHeaderAad = /* 需要认证的 MAC 头字节 */ {};

Bytes plaintext = makeBytes("MAC SDU");
ms.protect(frame, plaintext);

Bytes recovered;
bs.unprotect(frame, recovered);
```

线路集成时可使用 `encodeControlMessage`/`decodeControlMessage`，或直接通过 `ControlDispatcher::dispatch` 处理字节流；数据面将 `DataFrame::sealedPayload`（密文拼接 16 字节 CCM tag）交给 MAC 层。

## 目录

- `include/pkmv2/`：公共类型、密码原语、窗口、消息和引擎接口。
- `src/`：AES、CMAC、CCM、PN 窗口、编解码、时钟/随机源和状态机实现。
- `tests/test_pkmv2.cpp`：无外部测试框架的 CTest 回归程序。
- `examples/demo.cpp`：MS/BS 完整握手、数据保护、重放拒绝、轮换和过期演示。
