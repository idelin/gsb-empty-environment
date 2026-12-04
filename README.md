# LDACS 帧认证库（`ldacs-auth`）

面向民航 L 波段数字航空通信系统（LDACS）空地小区切换与时隙调度场景的可嵌入 **C++17** 帧认证库。库完全基于 C++17 标准库，**自行实现** SHA-256、HMAC-SHA-256、AES-128 与 AES-128-GCM、HKDF-SHA-256，不链接任何外部密码库。

它为航空通信协议宿主提供：控制/用户面帧头编解码、MAKE 会话根密钥派生、基于身份与计数器的唯一 Nonce、控制帧 HMAC-SHA-256 验签、DCH 用户面 AES-128-GCM 保护、按航空器维护的多帧抗重放滑动窗口、切换会话状态机与 GS 授权策略，可直接阻断伪造 BCCH 诱导切换、计数器回退/重放、跨 ICAO 地址密钥混用与 DCH 时隙篡改。

## 特性一览

- **帧格式**：固定 16 字节帧头 + 载荷 + 认证标签；支持 `BCCH / CCCH / DCCH / DCH` 四种帧类型，24 位 ICAO 地址、16 位 GS-ID、8 位信道标识、24 位超帧号、16 位多帧号、安全控制位（认证/加密/切换/方向/密钥纪元）与 16 位载荷长度。
- **密钥体系**：由 MAKE 会话根密钥（32 字节）经 HKDF-SHA-256 按 **上下行方向 × 信道类型（控制面/用户面）** 派生 32 字节控制面 MAC 密钥与 16 字节 DCH AEAD 密钥，派生信息同时绑定 ICAO、GS-ID、信道与密钥纪元。
- **Nonce**：12 字节结构化 Nonce 无损嵌入 `ICAO(3) ‖ GS-ID(2) ‖ 信道(1) ‖ 方向/纪元(1) ‖ 超帧(3) ‖ 多帧(2)`，同一密钥下元组唯一即 Nonce 唯一。
- **控制面**：`HMAC-SHA-256(控制密钥, 帧头 ‖ 载荷)`，标签 32 字节，常量时间比较。
- **用户面**：`AES-128-GCM`，Nonce 如上，AAD 为 16 字节序列化帧头；密文与明文等长，标签 16 字节；先验标签后交付明文。
- **抗重放**：每架航空器的每个链路上下文（ICAO/GS/信道/方向/信道类）维护 64 位位图滑动窗口，识别重复帧（`ReplayDetected`）与窗口外回退（`CounterRollback`）。
- **切换安全**：每航空器 `Attached ⇄ Pending` 状态机；切换命令只能由当前服务 GS 发出，目标 GS 必须在授权邻区名册内，切换序列号单调递增；支持完成/取消。
- **策略拦截**：GS 名册、DCH 信道白名单、BCCH/CCCH 仅下行、未知 ICAO 会话隔离等。
- **可验证**：自带零依赖测试框架与 20 个测试用例（含 SHA-256 / HMAC-RFC4231 / AES-FIPS-197 / GCM-NIST / HKDF-RFC5869 标准向量），并附端到端演示程序。

## 目录结构

```
├── CMakeLists.txt            # 静态库 ldacs_auth + 单元测试 + 演示
├── README.md
├── include/ldacs/
│   ├── ldacs.hpp             # 总头文件
│   ├── common.hpp            # 基础类型、大端编解码、错误码、常量时间比较
│   ├── sha256.hpp            # SHA-256（FIPS 180-4）
│   ├── hmac_sha256.hpp       # HMAC-SHA-256（RFC 2104）
│   ├── aes128.hpp            # AES-128 加/解密（FIPS 197，S 盒运行时生成）
│   ├── gcm128.hpp            # AES-128-GCM（NIST SP 800-38D，GHASH+CTR）
│   ├── hkdf.hpp              # HKDF-SHA-256（RFC 5869）
│   ├── frame.hpp             # 帧类型/方向/帧头/编解码
│   ├── nonce.hpp             # 12 字节唯一 Nonce 构造
│   ├── replay_window.hpp     # 滑动窗口 + 每航空器抗重放跟踪器
│   ├── handover.hpp          # 切换命令编码与切换状态机
│   ├── session.hpp           # AircraftProfile / AircraftSession 密钥派生
│   └── authenticator.hpp     # LdacsAuthenticator 门面（seal/verify/切换）
├── src/                      # 上述模块实现
├── tests/                    # 零依赖测试框架 + 20 个用例
│   ├── ldacs_test.hpp        # 注册式测试框架与 CHECK 宏
│   ├── main.cpp
│   ├── test_crypto.cpp       # 密码学标准向量与性质测试
│   ├── test_frame.cpp        # 帧 codec / Nonce / 滑动窗口
│   └── test_protocol.cpp     # 建链、切换、全部攻击拦截场景
└── examples/demo.cpp         # 端到端脚本化演示
```

## 线格式（v1）

完整帧：`[16 字节帧头][载荷（长度 = header.payloadLength）][标签]`。
控制帧标签为 32 字节 HMAC-SHA-256；DCH 帧标签为 16 字节 GCM 标签。

| 偏移 | 长度 | 字段 | 说明 |
| --- | --- | --- | --- |
| 0 | 1 | `version<<4 \| type` | 版本=1；类型 `1=BCCH 2=CCCH 3=DCCH 4=DCH` |
| 1 | 1 | `secctl` | bit7 AUTH，bit6 ENC，bit5 HANDOVER，bit0 DIR_UL（1=上行）；bit1–4 保留为 0 |
| 2–4 | 3 | ICAO 24 | 机载 24 位 ICAO 地址（大端，非 0） |
| 5–6 | 2 | GS-ID | 16 位地面站标识（大端） |
| 7 | 1 | Channel-ID | LDACS 信道/时隙标识 |
| 8–10 | 3 | Superframe | 24 位超帧号（大端） |
| 11–12 | 2 | Multiframe | 16 位多帧号（大端） |
| 13 | 1 | `hflags` | bit0 = keyEpoch（密钥纪元 0/1），其余保留为 0 |
| 14–15 | 2 | Payload-Length | 载荷字节数（大端，≤65535） |

切换命令载荷固定 12 字节：`version(1)=1 ‖ reason(1) ‖ targetGS-ID(2) ‖ targetChannel(1) ‖ targetSuperframe(4) ‖ hoSequence(2) ‖ reserved(1)=0`。

## 密码学与安全设计

- **密钥派生信息**：`"LDACS-AUTH-KDF/v1" ‖ infoVersion(1) ‖ direction(1) ‖ channelClass(1) ‖ epoch(1) ‖ ICAO(3) ‖ GS-ID(2) ‖ channel(1)`，经 HKDF-Extract（固定协议盐 = SHA-256 标签）+ HKDF-Expand 输出；控制面取 32 字节 MAC 密钥，用户面取 16 字节 AES 密钥。方向与信道类型是一级分离维度，身份字段提供额外绑定，杜绝跨地址/跨方向/跨信道密钥混用。
- **控制帧认证**：`tag = HMAC-SHA256(K_ctrl, header[0..15] ‖ payload)`；接收方先校验结构与策略，再验签，通过后才更新重放窗口。
- **用户面保护**：`(ciphertext, tag) = AES-128-GCM-Seal(K_data, nonce, AAD=header[0..15], plaintext)`；GCM 同时保护载荷机密性与帧头完整性（篡改信道/计数器/GS-ID/ICAO 都会导致标签失败）。
- **重放窗口**：统一序列 `seq = (superframe & 0xFFFFFF) << 16 | multiframe`（40 位）。窗口位图覆盖最近 64 个序号：新序号推进窗口；窗口内已见序号判重；落后窗口底沿判回退；窗口内未见过的乱序帧可被接受（标准滑动窗口语义）。
- **切换策略**：带 `HANDOVER` 位的 BCCH/DCCH 必须携带可解码切换命令；`acceptCommand` 依次校验发送方 `GS-ID == 当前服务 GS`、目标 GS 在授权名册、目标≠当前服务、`hoSequence` 单调递增；任一不满足均返回具体错误且**不改变**切换状态。

## 构建与测试

要求 CMake ≥ 3.16 与支持 C++17 的编译器（Apple Clang / GCC / Clang 均可），无需任何第三方依赖。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure

# 或直接运行测试/演示
./build/ldacs_tests
./build/ldacs_demo
```

CMake 选项：`-DLDACS_BUILD_TESTS=OFF`、`-DLDACS_BUILD_EXAMPLES=OFF`。

> macOS 说明：若宿主未设置有效 `xcode-select` 开发者目录，`/usr/bin/ar`、`/usr/bin/ranlib` 是会报错的桩程序；`CMakeLists.txt` 在 Apple 平台会自动回退使用 `/Library/Developer/CommandLineTools/usr/bin/ar` 与 `ranlib`。Linux 平台使用系统默认归档器。

在其他工程中嵌入：

```cmake
add_subdirectory(path/to/ldacs-auth)
target_link_libraries(your_target PRIVATE ldacs_auth)
```

或直接将 `include/` 加入头文件路径并链接 `libldacs_auth.a`。

## 快速使用

```cpp
#include "ldacs/ldacs.hpp"
using namespace ldacs;

Key32 makeRoot{}; // 由 MAKE 会话建立流程安全分发的 32 字节根密钥

AircraftProfile profile;
profile.icaoAddress = 0x7C8A12;          // 24 位 ICAO
profile.makeRoot = makeRoot;
profile.homeGsId = 0x1101;               // 初始服务 GS
profile.authorizedGs = {0x1101, 0x2202};// 授权 GS 名册
profile.authorizedDataChannels = {7, 12};

// 地面站宿主：按 ICAO 注册多架航空器
LdacsAuthenticator gs(Role::GroundStation, 0x1101);
gs.addAircraft(profile);

// 机载宿主：只注册本航空器
LdacsAuthenticator ac(Role::Aircraft);
ac.addAircraft(profile);

FrameHeader h;
h.type = FrameType::BCCH;
h.direction = Direction::Downlink;
h.icaoAddress = 0x7C8A12;
h.gsId = 0x1101;
h.channelId = 7;
h.superframe = 100;
h.multiframe = 0;

SealResult sealed = gs.sealControl(h, Bytes{'h','e','l','l','o'});
VerifyOutcome result = ac.verify(sealed.frame);   // ok() 为真即认证通过

// DCH 用户面
h.type = FrameType::DCH;
SealResult data = gs.sealData(h, Bytes{/* 明文时隙载荷 */});
VerifyOutcome opened = ac.verify(data.frame);    // opened.plaintext 为明文

// 合法切换：服务 GS 签发 BCCH 切换命令，机载验证后完成
HandoverCommand ho{/* targetGsId=0x2202, targetChannelId=12, hoSequence=1 */};
SealResult hoFrame = gs.sealHandoverCommand(h /*BCCH, DL*/, ho);
VerifyOutcome hoResult = ac.verify(hoFrame.frame); // hoResult.handoverCommand
ac.completeHandover(0x7C8A12, 0x2202, 12);
```

`VerifyOutcome::error` 取值见 `ldacs::AuthError`（`common.hpp`），每个失败码都有 `errorString()` 可读描述。

## 测试覆盖（20 个用例）

- 密码学标准向量：SHA-256（空串/`abc`/多块长消息 + 流式一致性）、HMAC-SHA-256 RFC 4231 三组向量及篡改检测、AES-128 FIPS-197 向量加密/解密、AES-128-GCM NIST 向量（精确密文与标签）、GCM 多长度往返与 AAD/密文/标签/密钥篡改、HKDF-SHA-256 RFC 5869 Case 1。
- 帧与窗口：四种帧类型全字段往返与线字节布局、九类畸形结构拒绝、Nonce 七要素唯一性、滑动窗口重复/乱序/回退与多上下文隔离。
- 协议场景：建链（BCCH/CCCH/DCCH/DCH 双向、密钥方向分离）、完整切换（命令接受→Pending→错误完成目标被拒→正确完成→目标 GS 双向业务）、切换取消与序列号重发策略。
- 干扰拦截：坏 MAC/载荷篡改的伪造 BCCH、切换帧重放、计数器回退、外国根密钥伪装服务 GS、未入名册 GS、非服务邻区 GS 诱导切换、非法切换目标、跨 ICAO 改写/异密钥混用、DCH 密文/帧头/标签篡改、非法 DCH 信道、BCCH/CCCH 上行误用、未知 ICAO、失败时不泄露明文。

运行 `./build/ldacs_demo` 可看到上述建链、切换与攻击拦截的脚本化输出。

## 威胁与防护映射

| 威胁 | 库内机制 | 对应测试 |
| --- | --- | --- |
| 伪造地面站 BCCH/CCCH/DCCH | HMAC-SHA-256 + 按 ICAO/方向/信道派生密钥；标签常量时间校验 | `attack_forged_bcch_with_bad_mac_is_blocked`、`attack_rogue_ground_station_...` |
| 伪造 BCCH 诱导切换 | 切换命令仅接受当前服务 GS；目标名册/同站/序列号策略；状态机原子迁移 | `protocol_handover_*`、`attack_rogue_ground_station_...` |
| 多帧计数器回退/重放 | 每上下文 64 位滑动窗口，重复 `ReplayDetected`、越窗回退 `CounterRollback` | `replay_sliding_window_*`、`attack_replayed_handover_...` |
| 跨机载地址密钥混用 | 每 ICAO 独立 MAKE 根与会话；ICAO 参与 KDF 与被签名/AAD 数据；未知 ICAO 隔离 | `attack_cross_aircraft_key_mixing_blocked` |
| 未授权 DCH 时隙篡改 | AES-GCM 密文+帧头 AAD 认证；信道白名单；标签失败不交付明文 | `attack_dch_slot_tampering_and_channel_policy_blocked` |
| 重放合法切换命令 | 密码学验证后入窗，重复帧在切换策略前被拒 | `attack_replayed_handover_and_counter_rollback_blocked` |

## 原始任务需求

> 民航 L 波段数字航空通信系统（LDACS）在空地小区切换与时隙调度期间，伪造地面站广播控制帧（BCCH）或资源分配帧（CCCH/DCCH）可直接劫持机载链路。需要为航空通信协议宿主提供一套可嵌入的 C++17 LDACS 帧认证库，完全基于 C++17 标准库并自实现 HMAC-SHA-256 与 AES-128-GCM，不依赖外部库。
>
> 该库须解码控制与用户面帧头（帧类型 BCCH/CCCH/DCCH/DCH、24 位机载 ICAO 地址、地面站标识 GS-ID、超帧号 Superframe、多帧号 Multiframe、安全控制位及载荷长度），由 MAKE 会话根密钥按上下行方向与信道类型派生控制面 MAC 密钥与用户面 AEAD 密钥。利用 ICAO 地址、GS-ID、信道标识与超帧/多帧计数器构造唯一 Nonce，对控制帧执行 HMAC-SHA-256 验签、对 DCH 用户面实施 AES-128-GCM 保护。为每架航空器维护多帧抗重放滑动窗口与切换会话状态，阻断伪造地面站 BCCH 诱导切换、多帧计数器回退、跨机载地址密钥混用及未授权 DCH 时隙篡改。附 CMake 构建文件与单元测试，校验建链、切换与干扰帧拦截。

本仓库即该需求的完整实现与验证。
