# UHF RFID AES-128 鉴权引擎

纯 C++17、零第三方依赖的 UHF RFID 读写器安全中间件鉴权引擎。实现 ISO/IEC 18000-63 / ISO/IEC 29167-10 Crypto Suite 0（AES-128）风格的 TAM1、TAM2、MAM1、MAM2 状态机，包含自有 AES-128、ECB/CBC、MSB-first 位级报文编解码、128 位域绑定分组、TAM2 受保护内存 CBC 链校验，以及克隆、重放、降级、中继和暴力破解拦截。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
(cd build && ctest --output-on-failure)
```

测试可执行文件也可直接运行：

```bash
./build/rfid_auth_tests
```

仅构建库、关闭测试：

```bash
cmake -S . -B build -DRFID_AUTH_BUILD_TESTS=OFF
cmake --build build
```

代码只使用 C++17 标准库。AES-128 已通过 FIPS-197 已知答案向量和 NIST SP 800-38A CBC 向量；完整测试包含 11 个测试用例、203 项检查，并已在 Apple Clang 21 下以 `-Wall -Wextra -Wpedantic -Werror` 及 AddressSanitizer + UndefinedBehaviorSanitizer 验证。

## 目录

- `include/rfid/aes128.hpp`：AES-128 块密码、ECB、CBC。
- `include/rfid/bit_stream.hpp`：MSB-first 位写入/读取。
- `include/rfid/protocol.hpp`：报文、枚举、常量、策略组件和 `ReaderAuthEngine` API。
- `src/aes128.cpp`：AES-128 与 CBC/ECB 实现。
- `src/wire_codec.cpp`：按位打包报文、随机源、时钟、重放缓存、失败计数和密钥库。
- `src/crypto_suite.cpp`：规范常量分组、域令牌、会话绑定 CBC IV。
- `src/auth_engine.cpp`：读写器 TAM/MAM 状态机与攻击判定。
- `tests/test_auth_engine.cpp`：四类流程和全部防克隆/攻击拦截测试。

## 位级报文格式

`AuthenticateCommand` 与 `CryptoResponse` 使用同一套 MSB-first 负载布局；空中接口命令码/响应码由 18000-63 帧外层承载。固定头部共 207 bit，按 1 bit 零填充到 26 字节，随后是 16 字节认证令牌和可选的整 128 位块保护数据。

| 字段 | 位宽 | 说明 |
| --- | ---: | --- |
| CSI | 8 | Crypto Suite Identifier，固定 `0x00` |
| Step | 1 | `0`=First，`1`=Second |
| Profile | 2 | `00`=TAM1，`01`=TAM2，`10`=MAM1，`11`=MAM2 |
| KeyID | 8 | 密钥表索引 |
| IChallenge | 80 | 读写器挑战 |
| TChallenge | 80 | 标签挑战 |
| ProtMode | 2 | `00`=Plain，`01`=AES-CBC；TAM2 必须为 `01` |
| MemArea | 2 | 内存区选择器 |
| MemOffset | 16 | 128 位块偏移 |
| BlockCount | 8 | 128 位块数量 |
| Authenticator | 128 | AES-ECB 域绑定令牌 |
| ProtectedData | 128×N | TAM2 CBC 密文块 |

编解码入口为 `rfid::auth::encodeAuthenticateCommand`、`decodeAuthenticateCommand`、`encodeCryptoResponse` 和 `decodeCryptoResponse`。截断帧、错误 CSI、非整块负载和非法枚举均返回 `Status::code`。

## 128 位密码分组

引擎集中使用题设规定的域常量：

```cpp
inline constexpr std::uint16_t kCTam  = 0x96C5U; // TAM1/TAM2
inline constexpr std::uint16_t kCMam1 = 0x1D4AU; // MAM1
inline constexpr std::uint16_t kCMam2 = 0x82B5U; // MAM2
```

每个 AES 输入块按大端构造：

| 字节偏移 | 长度 | 内容 |
| --- | ---: | --- |
| 0–1 | 16 bit | `C_TAM` / `C_MAM1` / `C_MAM2` |
| 2–3 | 16 bit | `TRnd` |
| 4–13 | 80 bit | 角色绑定挑战（TAM/MAM1 用 IChallenge；MAM2 读写器证明用 TChallenge；MAM2 标签确认用 IChallenge） |
| 14 | 8 bit | KeyID |
| 15 | 8 bit | `Profile[3:0] << 4 | TokenRole[3:0]` 上下文域 |

上下文字节包括 TAM1 标签证明 `0x01`、TAM2 标签证明 `0x11`、MAM1 标签证明 `0x21`、MAM2 读写器证明 `0x32`、MAM2 标签确认 `0x33`，以及 TAM2 CBC IV 绑定 `0x1F`。即使两个配置档共享 `C_TAM=0x96C5`，错误 Profile/Role 的令牌也不能被另一阶段接受。

TAM2 的 CBC IV 不在线上传送，而是由 `AES-128(Key, C_TAM2 ‖ TRnd ‖ IChallenge ‖ KeyID ‖ 0x1F)` 派生；保护内存使用标准 CBC 链：

```text
C_i = AES-Encrypt(Key, P_i XOR C_{i-1}), C_0 = IV
P_i = AES-Decrypt(Key, C_i) XOR C_{i-1}
```

解密后的每个 128 位块与读写器安全配置中的资产内存镜像常量时间比较。

## 认证状态机

### TAM1

1. 读写器生成 80 bit IChallenge，构造 `Profile=TAM1, Step=First` 的 Authenticate。
2. 标签生成 16 bit TRnd，返回 `AES-ECB(Key, 域分组)` 作为 Crypto-Response 令牌。
3. 读写器解密并校验常量、上下文、KeyID、IChallenge 和 TRnd；成功后标签认证完成。

### TAM2

1. 读写器指定 `ProtMode=AesCbc`、内存区、块偏移和块数，并发送 IChallenge。
2. 标签返回 TAM2 域令牌，以及用会话绑定 CBC 链加密的受保护内存块。
3. 读写器先拒绝 `ProtMode=Plain` 或描述符不一致，再派生 IV、执行定制 CBC 解密并逐块核对资产镜像。

### MAM1 / MAM2

1. `MAM1`：读写器发送 IChallenge；标签返回 TChallenge 和绑定 `C_MAM1` 的标签令牌。读写器验证标签持有正确 Key。
2. `MAM2`：读写器构造绑定 `TChallenge` 与 `C_MAM2/InterrogatorProof` 的读写器令牌并发送第二阶段 Authenticate。
3. 标签验证读写器令牌后返回绑定 `IChallenge` 与 `C_MAM2/TagAcknowledgement` 的确认令牌；读写器验证后标记双向认证完成。

## 安全拦截映射

| 攻击/故障 | 引擎判定 | 测试 |
| --- | --- | --- |
| MAM 会话降级到 TAM1/TAM2 | `Error::ProfileDowngrade` | `test_mam_to_tam1_downgrade_blocked` |
| 跨配置档或跨角色反射常量/令牌 | `Error::CrossProfileReflection` | `test_cross_profile_constant_reflection_blocked` |
| 重复 IChallenge / 重放完整响应 | `Error::ReplayDetected` | `test_tam1_full_flow_and_replay`、MAM 流程 |
| TAM2 保护块改为明文 ProtMode | `Error::ProtectionDowngrade` | `test_tam2_encrypted_memory_and_protection_downgrade` |
| 挑战响应超过时延阈值 | `Error::RelayDelay` | `test_relay_delay_threshold` |
| 单 KeyID 连续失败超限 | `Error::KeyLocked` / `FailureTracker` | `test_keyid_brute_force_lockout` |
| 错误密钥克隆标签 | `TokenInvalid` / `CrossProfileReflection` | `test_clone_and_memory_tamper_rejected` |
| 密文篡改或资产块不一致 | `Error::MemoryVerificationFailed` | `test_clone_and_memory_tamper_rejected` |
| 截断帧或错误 CSI | `TruncatedFrame` / `InvalidCsi` | `test_bit_packing_and_codec_roundtrip` |

默认 `EngineConfig` 使用 250 ms 单次挑战响应阈值、5 次连续失败锁定、30 秒锁定窗口和最多 32 个内存块。随机源和时钟均可注入；单元测试使用 `SequenceRandom` 与 `ManualClock` 保证可重复。

## 快速使用

```cpp
#include "rfid/rfid_auth.hpp"

using namespace rfid::auth;

Key128 key{};  // 从安全密钥表或 KMS 载入 16 字节 AES-128 密钥

EngineConfig config;
config.responseTimeoutMs = 250;

SystemRandom random;
SystemClock clock;
ReaderAuthEngine engine(config, random, clock);
engine.keyStore().putKey(/*keyId=*/1, key);

AuthSession session;
Bytes commandWire;
Status started = engine.startSession(
    session, commandWire, Profile::Tam2, /*keyId=*/1,
    MemoryDescriptor{/*area=*/0, /*offsetBlocks=*/4, /*blockCount=*/2});
if (!started.ok()) {
    // 处理锁定、重放、参数或密钥错误。
}

// 通过 UHF 链路发送 commandWire，并接收标签 Crypto-Response：
CryptoResponse response;
Bytes responseWire = /* 空中接口返回的位打包报文 */;
Status decoded = decodeCryptoResponse(responseWire, response);

VerificationReport report;
Status verified = engine.handleResponse(session, response, report);
if (verified.ok()) {
    // report.protectedMemory 为已核对的 TAM2 明文资产块。
}
```

MAM 流程在首次 `handleResponse` 返回后检查 `session.phase == SessionPhase::Mam1Verified`，调用 `buildMutualSecondCommand` 构造 MAM2 命令，再用 `handleResponse` 处理最终标签确认。

## 嵌入式集成说明

- 库目标为静态库 `rfid_auth`，公共头位于 `include/rfid/`，可直接加入固件构建。
- 所有报文均为 `std::vector<std::uint8_t>`；若目标平台禁止动态分配，可将编解码接口替换为固定缓冲版本，核心 AES 和分组函数不依赖堆。
- `ReaderAuthEngine` 不是线程安全对象；每个 RFID 通道/事务应持有独立会话或由中间件加锁。
- 生产环境应使用硬件密钥存储/安全元件提供 `Key128`，不要把测试密钥写入固件。
- 时延阈值应按实际 RF 前向/反向链路、碰撞与重传预算校准；`ManualClock` 可用于协议回归，生产可替换为单调时钟。

## 标准常量适配说明

本实现严格采用任务书指定的 Crypto Suite 0 域常量：`C_TAM=0x96C5`、`C_MAM1=0x1D4A`、`C_MAM2=0x82B5`，并按任务书要求使用 16 位 `TRnd`。这些常量集中在 `include/rfid/protocol.hpp`，分组构造集中在 `src/crypto_suite.cpp`。

公开的 ISO/IEC 29167-10:2017 摘录中，MAM 响应常量曾列出 `C_MAM1=DA83h`、12 位 `C_MAM2=DA8h`，AES-128 TAM 示例中的 `TRnd` 为 32 位。若后续目标是与已认证的正式标准标签/读写器互操作，应在适配层替换这些常量与分组宽度，并复用本引擎的 AES、位流、状态机、重放/锁定和攻击判定框架。
