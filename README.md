机载通信管理单元（CMU）与地面航司服务网关通过 ACARS 数据链交换飞行计划与维护指令时，需依据 ARINC 823（ACARS Message Security, AMS）建立端到端消息保护，防止无线电链路上的报文伪造、旧会话重放与地面站冒充。请为该 C++17 航电仿真宿主实现可嵌入的 ARINC 823 协议引擎。

协议报文与密钥层级：AMS 消息由固定首部（版本号、`MsgType`：`S_INIT`/`S_RESP`/`S_DATA`/`S_REKEY`/`S_ERR`、保护模式 `ProtectMode`：无/仅 MAC/加密+MAC、时间戳、消息计数 `MsgCount`、飞机标识 `AircraftID` 与地面实体标识 `GroundID`）及可变载荷与认证标签构成。会话建立通过 `S_INIT` 与 `S_RESP` 完成双向随机数交换与共享密钥派生（KDF 可基于内置 SHA-256 构造，非对称验签通过宿主回调注入），为上行（Ground-to-Air）与下行（Air-to-Ground）分别派生独立的会话认证密钥与加密密钥，避免双向密钥混用引发反射攻击。

核心安全不变量：1）方向与实体绑定：每个会话上下文严格绑定 `(AircraftID, GroundID, PolicyID, Direction)`，将下行方向收到的 `S_DATA` 原样反射回上行端时必须因方向密钥与计数器空间不匹配而被拒绝；2）时间戳与单调计数双校验：`S_INIT`/`S_RESP` 携带的时间戳必须在可配置时钟偏差窗口内，会话建立后的 `S_DATA` 要求 24 位 `MsgCount` 严格递增（或落入有限抗重放窗口且不重复），且不得接受 `MsgCount` 回绕后的旧密钥帧，触发计数器阈值前必须发起 `S_REKEY` 并销毁旧会话密钥；3）防策略降级：若机载安全策略表规定某 `GroundID` 的特定消息类别强制采用加密+MAC，收到仅 MAC 或明文 `ProtectMode` 时必须拒绝；4）握手转录完整性：`S_RESP` 认证标签须覆盖 `S_INIT` 的完整首部与双方随机数，防止中间人篡改协商参数；5）异常报文限流与状态防重置：未通过认证的 `S_ERR` 或 `S_INIT` 不得清除已建立会话的密钥与计数器状态。

以 C++17 标准库独立完成，无外部依赖，在 macOS 环境下无告警编译，附带自包含单元测试覆盖双向会话建立、反射攻击拦截、策略降级拒收、计数器耗尽重协商与未认证重置防护。

## 实现概览

本目录提供一个可嵌入航电仿真宿主的 ARINC 823 AMS 参考协议引擎，仅使用 C++17 标准库。内置 SHA-256、HMAC-SHA256、HKDF-SHA256、安全随机数和常量时间比较；非对称签名/验签不内置密码算法，而是通过宿主回调注入，便于接入手边的 PKI、Ed25519、ECDSA 或真实航电密钥服务。

主要文件：

- `include/arinc823/ams823.hpp`：公共 API、线格式类型、策略表、方向通道和端点状态机。
- `src/crypto.cpp`：SHA-256、HMAC、HKDF、随机字节与安全擦除。
- `src/ams823.cpp`：AMS 帧编解码、密钥层级、重放窗口、策略校验、握手、`S_REKEY` 和限流。
- `tests/test_ams823.cpp`：零外部测试框架的自包含单元测试。
- `CMakeLists.txt`：静态库、测试可执行文件和 CTest 配置。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel
ctest --test-dir build --output-on-failure
./build/test_ams823
```

项目使用 `-Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion`，并已在 macOS Apple Clang 上以 `-Werror` 完成编译和测试。当前环境中的 `/usr/bin/ar` 是触发 `xcode-select` 的系统垫片；`CMakeLists.txt` 会优先定位 Command Line Tools 或 Xcode 下的真实 `ar`/`ranlib`。

## 受控线格式

`AmsFrame::encode()` 输出自描述 AMS 数据报。固定首部为 66 字节，全部采用大端编码：

| 偏移 | 长度 | 字段 |
|---:|---:|---|
| 0 | 1 | 版本号 `version` |
| 1 | 1 | `MsgType`：`S_INIT=1`、`S_RESP=2`、`S_DATA=3`、`S_REKEY=4`、`S_ERR=5` |
| 2 | 1 | `ProtectMode`：`None=0`、`MacOnly=1`、`EncryptMac=2` |
| 3 | 1 | 标志位（`S_REKEY` 请求/响应） |
| 4 | 8 | Unix 毫秒时间戳 |
| 12 | 3 | 24 位 `MsgCount` |
| 15 | 1 | `Direction`：`GroundToAir=1`、`AirToGround=2` |
| 16 | 1 | 密钥 epoch |
| 17 | 1 | 保留 |
| 18 | 16 | `AircraftID`，NUL 填充 |
| 34 | 16 | `GroundID`，NUL 填充 |
| 50 | 16 | `PolicyID`，NUL 填充 |

`S_INIT` 与 `S_RESP` 的载荷包含 32 字节随机数和长度前缀签名；`S_RESP` 的 32 字节 HMAC 标签覆盖 `S_INIT` 完整首部、双方随机数、`S_RESP` 首部及其载荷。`S_DATA` 载荷为 `u16 category_len + category + body`；`EncryptMac` 时 `body` 是使用方向加密密钥和 `(direction, epoch, MsgCount)` 派生的 HMAC-SHA256 计数器密钥流密文，认证采用 encrypt-then-MAC。

握手时由预置共享密钥和双方随机数经 HKDF 派生会话根密钥，再为 `GroundToAir` 与 `AirToGround` 分别派生独立的 32 字节 MAC 密钥和 32 字节加密密钥，并将 `AircraftID`、`GroundID`、`PolicyID`、方向和 epoch 写入 KDF info。

## 安全不变量映射

- 方向与实体绑定：`AmsDirectionChannel` 构造时绑定 `(Direction, EntityIds)`；两个方向使用不同密钥和独立计数/重放状态。把下行 `S_DATA` 原样送入上行接收通道时，HMAC 校验先失败，测试断言 `AuthenticationFailed`。
- 时间戳与计数：握手时间戳使用可配置 `clock_skew_ms`；所有受保护帧均检查时间窗。24 位计数由 `ReplayWindow` 维护 32 位滑动位图，拒绝零值、超范围、重复和窗外旧计数；`0xFFFFFF` 后回到低位的绕回帧会被拒绝。
- 防策略降级：`PolicyTable` 按 `GroundID + PolicyID + category` 查找最低强制模式，枚举强度为 `None < MacOnly < EncryptMac`。机载策略对 `maintenance-command` 强制 `EncryptMac` 时，`MacOnly` 和 `None` 均返回 `PolicyDowngrade`。
- 握手转录完整性：签名回调验证覆盖完整首部与随机数；`S_RESP` HMAC 标签绑定 `S_INIT` 首部和双方随机数。篡改首部时间字节、响应标签或伪造签名都会被拒绝。
- 计数器耗尽重协商：配置 `rekey_at_count` 后，`S_DATA` 在到达阈值计数时返回 `RekeyRequired`；`AmsEndpoint::start_rekey()` 发起带新随机数的 `S_REKEY`，响应通过旧方向密钥认证并绑定请求随机数。双方派生 epoch+1 的新密钥后，旧密钥字节被安全擦除，计数窗口重置；旧 epoch 帧再处理时因密钥已销毁而认证失败。
- 异常限流与状态防重置：端点维护滑动失败窗口，超过 `max_failures_per_window` 后返回 `RateLimited`。解码失败、错误标签、伪造 `S_INIT` 和未认证 `S_ERR` 都不会安装或清除会话；测试在攻击前后比较 established 状态、发送计数和接收高水位，并验证后续双向数据仍可正常收发。

## 宿主集成示例

```cpp
arinc823::AmsConfig config;
config.provisioned_secret = /* 由安全密钥库注入的 32 字节预置密钥 */;
config.clock_skew_ms = 5000;
config.rekey_at_count = 0xFFFF00;

arinc823::EntityIds ids{"AC-TEST-01", "GND-01", "POL-A"};
arinc823::PolicyTable policy(arinc823::ProtectMode::EncryptMac);
policy.add_rule("GND-01", "POL-A", "maintenance-command",
                arinc823::ProtectMode::EncryptMac);

arinc823::SignatureCallbacks callbacks;
callbacks.verify = [](const std::string& signer, const arinc823::Bytes& transcript,
                      const arinc823::Bytes& signature) {
    return host_pki_verify(signer, transcript, signature);
};
callbacks.sign = [](const std::string& signer, const arinc823::Bytes& transcript) {
    return host_pki_sign(signer, transcript);
};

arinc823::AmsEndpoint air(config, arinc823::Role::Aircraft, ids, policy, callbacks);
arinc823::AmsEndpoint ground(config, arinc823::Role::Ground, ids, policy, callbacks);

auto init = air.start_handshake();
auto response = ground.process(init.value);
air.process(response.response);

auto frame = air.send_data("maintenance-command", payload,
                           arinc823::ProtectMode::EncryptMac);
auto incoming = ground.process(frame.value);
```

生产部署时应使用可信时钟、真实 PKI 回调、受保护的密钥存储和 ACARS 传输分帧适配器；本引擎的线格式是任务要求范围内的自包含 AMS 参考配置，不声称与特定厂商 ARINC 823 实现逐字节互通。

## 测试覆盖

`tests/test_ams823.cpp` 包含 10 个测试：

- SHA-256/HMAC/HKDF 已知向量与常量时间比较回归；
- 双向握手和双向 `S_DATA`；
- `S_INIT`/`S_RESP` 转录篡改拒绝；
- 上下行反射攻击与方向密钥隔离；
- 策略强制加密并拒绝 MAC-only/明文降级；
- 计数阈值、`S_REKEY`、epoch 切换和旧密钥帧销毁；
- 伪造 `S_ERR`/`S_INIT` 不重置会话；
- 异常报文限流与窗口恢复；
- `PolicyID` 元组不匹配；
- 24 位计数窗口、重复和绕回拒绝。
