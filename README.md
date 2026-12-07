# nfcsec — 零依赖 C++17 NFC-SEC 安全通道库

面向近场通信终端控制器（NFCIP-1 / ISO/IEC 18092 协议栈）的可嵌入安全通道实现，
依据 **ECMA-385 / ISO/IEC 13157-1（NFC-SEC 框架与 SCH 协议）** 与
**ECMA-386 / ISO/IEC 13157-2（NFC-SEC-01）** 的报文结构与状态机，
并按本任务的加固密码画像实现：库内自带 **SHA-256 / HMAC-SHA-256 / HKDF-SHA-256**
与 **AES-128-GCM**，ECDH 由调用方通过回调注入（可对接安全元件 / HSM / 平台 ECDH）。

- 纯 C++17，**零第三方依赖**，仅使用标准库；可编译为静态库嵌入固件/终端栈。
- 完整编解码 NFC-SEC 二进制 PDU：`SEP(1) | PID(1) | Payload`，覆盖
  `ACT_REQ / ACT_RES / VFY_REQ / VFY_RES / ENC / TER(TMN)`。
- 严格状态机 `ACT -> VFY -> ENC -> TER`，并对降级、反射、重放、序号回退/满值、
  TER 后残余帧注入全部 fail-closed 阻断。
- 自带 30 个测试用例 / 300+ 断言（含 NIST/RFC 已知向量、全流程、全部攻击场景）
  与一个端到端演示程序。

## 目录结构

```
include/nfcsec/
  nfcsec.hpp     伞头文件（一次性包含全部 API）
  error.hpp      ErrorCode 与 NfcSecError
  bytes.hpp      Bytes、大端编解码、常量时间比较、安全清零、CSPRNG
  crypto.hpp     Sha256 / Hmac / HKDF / Aes128 / AES-128-GCM 声明
  pdu.hpp        SEP/PID 常量、Frame、ACT/VFY/ENC/TER 编解码、IV 构造
  session.hpp    SecureChannel 状态机、KEX 回调、SessionConfig/SessionKeys
src/             上述接口的自包含实现（7 个编译单元）
tests/           零依赖测试框架 + 密码向量/PDU/会话攻击测试 + 测试用 DH 替身
examples/        secure_chat_demo.cpp 双端点全流程与攻击阻断演示
CMakeLists.txt   库 + 测试 + 示例 + 安装规则
```

## 线协议格式

所有 PDU 均为 `SEP | PID | Payload`（与 ECMA-385 Figure 3 一致；本实现对所有报文
统一携带 PID 字节，使 PID 降级检测在每个阶段都生效）。

**SEP 控制头（1 字节，ECMA-385 §11.1）**

| 位段 | 含义 |
| --- | --- |
| bit 7..6 | RFU（编码为 0） |
| bit 5..4 | SVC 服务码：`00`=SSE，`01`=SCH（本库仅实现 SCH） |
| bit 3..0 | MSG 报文码（ECMA-385 Table 3） |

SCH 下各报文 SEP 字节固定为：

| 报文 | MSG | SEP | 说明 |
| --- | --- | --- | --- |
| ACT_REQ | 0x0 | `0x10` | 激活请求：版本、提议 PID 列表、16B 挑战 `C_I`、ECDH 公钥 blob |
| ACT_RES | 0x1 | `0x11` | 激活响应：版本、选定 PID、16B 挑战 `C_R`、ECDH 公钥 blob |
| VFY_REQ | 0x2 | `0x12` | 发起方双向密钥确认标签（32B HMAC-SHA-256） |
| VFY_RES | 0x3 | `0x13` | 响应方双向密钥确认标签（32B HMAC-SHA-256） |
| ENC | 0x4 | `0x14` | 加密数据：`u32be seq | ciphertext | u8[16] GCM tag` |
| TER（标准名 TMN） | 0x5 | `0x15` | 终止：1B 原因码（0=正常，1=中止） |
| ERROR | 0x6 | `0x16` | 保留识别 |

**PID（1 字节，ECMA-385 §11.2）**：`0x00` 明文透传（本库明确拒绝）、
`0x01` NFC-SEC-01（本库实现的加固画像）、`0x02/0x03/0x04` 为其他 NFC-SEC 标准
（本构建不实现，收到即 `BadPid`）。

**ACT 载荷**（所有多字节整数大端）：

```
ACT_REQ = u8 version(=1) | u8 offered_count | u8 offered_pid[count]
        | u8[16] C_I | u16be pub_len | pub_I
ACT_RES = u8 version(=1) | u8 selected_pid | u8[16] C_R
        | u16be pub_len | pub_R
```

本库发起方只提议 `[0x01]`，响应方永远选择 `0x01`；任何 `0x00` 明文协商都会触发
`DowngradeDetected` 并将会话置为 `Failed`。

## 密钥派生与密钥确认

1. 双方各生成 16 字节随机挑战（可注入 `RandomFn`，默认使用平台 CSPRNG：
   macOS/iOS `arc4random_buf`、Linux `getrandom`、其余回退 `std::random_device`）。
2. ACT 帧交换不透明 ECDH 公钥 blob；调用方注入的
   `KexCallbacks{ generate_local_public, compute_shared_secret }`（或适配
   `IKeyExchange`）完成 ECDH，返回 ≥16 字节共享秘密 `Z`。
3. 以 `salt = "NFCSEC-01-KDF-SALT-v1" || PID || C_I || C_R`、`IKM = Z` 做
   HKDF-Extract(SHA-256) 得到主密钥 `PRK`，再用带域分离标签的 HKDF-Expand 派生：
   - `K_IR`（16B AES-128，发起方→响应方读写方向密钥）
   - `K_RI`（16B AES-128，响应方→发起方方向密钥）
   - `K_VI` / `K_VR`（各 32B HMAC-SHA-256，分别用于两个方向的 VFY 标签）
4. VFY 标签为
   `HMAC(K_Vx, "NFCSEC-01-VFY-CONFIRMATION-v1" || role || msg || u32be(len(T)) || T)`，
   其中 `T` 是握手线字节转录：
   - `T_I`（VFY_REQ）绑定 `ACT_REQ || ACT_RES`；
   - `T_R`（VFY_RES）绑定 `ACT_REQ || ACT_RES || VFY_REQ`。

   角色/方向专属密钥、报文类型与转录长度同时入 MAC，因此跨方向反射标签、
   跨会话重放 VFY、篡改挑战导致转录分叉均会 `KeyConfirmFailed`。标签用常量时间比较。

## 数据平面（ENC）

- 每方向独立维护 `uint64` 计数，线上序号为低 32 位、单调严格递增，初值 0
  （可经 `SessionConfig::initial_send_sequence / initial_recv_sequence` 注入，
  用于断点续传与满值测试）。
- 12 字节 GCM IV 由序号与方向标志构造：
  `IV = "NFS1" || dir(1B) || 0x000000(3B) || u32be(seq)`，
  `dir=0` 为 I→R，`dir=1` 为 R→I。
- GCM AAD 绑定 `SEP || PID || u32be(seq)`；密钥按方向隔离。
- ENC 载荷为 `u32be(seq) || ciphertext || u8[16] tag`；接收端先做严格序号校验
  （必须恰好等于下一期望值，旧帧/回退/跳号/绕回一律 `SequenceReplay`），
  再以常量时间核验 16B 标签，失败抛 `AuthenticationFailed` 且不输出明文。
- 发送序号到达 `0xFFFFFFFF` 后再发送抛 `SequenceWrap`（禁止回绕）；
  接收端在接受 `0xFFFFFFFF` 后收到 `0x00` 同样按重放拒绝。

## 状态机与攻击阻断

```
Created ──start_activation()──▶ ActReqSent ──ACT_RES──▶ VfyReqSent
   │                                      │                    │
   │                              handle_act_request      handle_vfy_response
   │                                      ▼                    ▼
   │                                 ActResSent ──VFY_REQ──▶ Established
   │                                      │                    │
   │                              handle_vfy_request     seal()/open()
   │                                      ▼                    │
   │                                 Established ◀──────────────┘
   │                                                    │ terminate()/收 TER
   ▼                                                    ▼
   （任何握手/策略/确认失败）──▶ Failed            Terminated（终态）
```

| 威胁 | 阻断点 | 错误码 |
| --- | --- | --- |
| 未完成握手直接发 ENC（跳步） | `seal/open` 要求 `Established` | `InvalidState` |
| PID 降级为 `0x00` 明文透传 | 帧 PID/协商 selected PID/offer 全链路校验 | `DowngradeDetected` |
| 跨方向反射 VFY 标签 | 方向专属 HMAC 密钥 + role/msg/转录绑定 | `KeyConfirmFailed` |
| 篡改 VFY/挑战、转录分叉 | 双向标签常量时间核验 | `KeyConfirmFailed` |
| ENC 重放 / 序号回退 / 跳号 | 严格等值序号 + 认证后才推进 | `SequenceReplay` |
| 32 位序号满值回绕 | 发送侧耗尽检测 + 接收侧严格序号 | `SequenceWrap`/`SequenceReplay` |
| TER 后残余帧注入 | `Terminated/Failed` 终态优先拒绝一切帧 | `SessionTerminated` |
| ENC 跨方向反射 | 方向隔离密钥 + IV 方向标志 + AAD | `AuthenticationFailed` |
| 畸形/模糊 PDU | 严格长度/边界/尾随字节校验，异常类型化 | `MalformedPdu`/`BadSep` 等 |

## 构建与测试

要求 CMake ≥ 3.16 与支持 C++17 的编译器（已在 Apple clang 21 / macOS arm64、
CMake 4.2 下验证；Linux GCC/Clang 同样适用）。工程无任何第三方依赖。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

构建产物：静态库 `libnfcsec.a`、测试可执行文件 `nfcsec_tests`、演示 `nfcsec_demo`。
选项：`NFCSEC_BUILD_TESTS=ON/OFF`（默认 ON）、`NFCSEC_BUILD_EXAMPLES=ON/OFF`（默认 ON）。

> 注：在某些 macOS 沙箱中 `/usr/bin/ar` 是失效的 `xcode-select` shim；
> `CMakeLists.txt` 会在 Apple 平台自动回退到
> `/Library/Developer/CommandLineTools/usr/bin/ar`（若存在且未显式指定 `CMAKE_AR`），
> 因此直接 `cmake -S . -B build && cmake --build build` 即可工作。

单独编译演示（不依赖 CMake）：

```bash
clang++ -std=c++17 -Wall -Wextra -Iinclude \
    examples/secure_chat_demo.cpp src/bytes.cpp src/sha256.cpp \
    src/hmac_sha256.cpp src/aes128.cpp src/gcm.cpp src/pdu.cpp src/session.cpp \
    -o nfcsec_demo
```

密码学正确性由已知答案向量锁定：SHA-256/ HMAC-SHA-256（RFC 4231）、
HKDF-SHA-256（RFC 5869）、AES-128（FIPS-197 C.1）、AES-128-GCM（NIST
gcmEncryptExtIV128 向量及与 Node/OpenSSL 对拍的带 AAD 向量）。
测试还在 AddressSanitizer + UndefinedBehaviorSanitizer 下零报告通过。

## 快速使用

```cpp
#include <nfcsec/nfcsec.hpp>
using namespace nfcsec;

// 1) 注入调用方的 ECDH（示例为状态机回调；也可实现 IKeyExchange）
KexCallbacks kex;
kex.generate_local_public = [&]() -> Bytes { return my_ecdh.ephemeral_public(); };
kex.compute_shared_secret = [&](const Bytes& peer_pub) {
    return my_ecdh.shared_secret(peer_pub);  // 32 字节
};

SessionConfig initiator_cfg;
initiator_cfg.role = Role::Initiator;
initiator_cfg.kex = kex;
// initiator_cfg.random = my_rng;  // 可选：注入确定性/硬件随机源
SecureChannel alice(initiator_cfg);

SessionConfig responder_cfg = initiator_cfg;
responder_cfg.role = Role::Responder;
SecureChannel bob(responder_cfg);

// 2) 握手（PDU 由调用方在 NFCIP-1 DEP "Secure Data" 通道上透明转发）
Bytes act_req = alice.start_activation();
Bytes act_res = bob.handle_act_request(act_req);
Bytes vfy_req = alice.handle_act_response(act_res);
Bytes vfy_res = bob.handle_vfy_request(vfy_req);
alice.handle_vfy_response(vfy_res);

// 3) 保密数据收发（Bytes 即 std::vector<uint8_t>；可由字符串迭代器构造）
const std::string payload = "payload";
Bytes payload_bytes(payload.begin(), payload.end());
Bytes enc = alice.seal(payload_bytes);
Bytes plain = bob.open(enc);

// 也可用统一入口：ReceivedMessage msg = bob.receive(wire_pdu);

// 4) 终止
Bytes ter = alice.terminate(TER_REASON_NORMAL);
bob.receive(ter);
```

传输集成时，把每个 `SecureChannel` 产出的 PDU 作为 NFCIP-1 DEP 安全数据负载的
第 0 字节起发送（真实部署中 SEP 即 DEP 传输数据第 0 字节）；收到的字节原样喂给
`receive()` / 对应处理函数。所有违规均抛出 `nfcsec::NfcSecError`，可用
`error.code()` 与 `ErrorCode` 枚举分类处置（建议握手失败即销毁会话）。

## 边界与说明

- 本库不内置 ECDH 曲线运算：按任务要求以回调注入，测试用 `FakeDhKex`（2^61-1
  小群 DH + SHA-256）验证回调契约与状态机；产品集成请接入合规 ECDH
  （如 P-256 / X25519，对应 ECMA-386 NFC-SEC-01 或 ECMA-409 NFC-SEC-02）。
- 密码画像采用任务指定的 AES-128-GCM（16B 标签）+ HMAC-SHA-256；与 ECMA-386
  原版 NFC-SEC-01 的 AES-CBC/CTR + 24 位 SNV-MAC 线格式不同，本实现按任务书
  采用更强的 GCM 与 32 位序号，并保留标准的 `SEP/PID/MSG` 帧骨架与报文语义。
- `SecureChannel` 非线程安全；多线程使用需外部加锁。密钥材料在派生后尽力清零，
  但 `std::vector` 与回调侧的副本由调用方管理。
