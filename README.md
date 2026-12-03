# lorawan11 — 可嵌入的 LoRaWAN 1.1 安全核验组件（C++17，零外部依赖）

面向低功耗广域网（LPWAN）网络服务器 MAC 层引擎的安全核验库。覆盖上行数据帧与入网（JoinAccept）流程中的核心防护：

- **MHDR / FHDR 解析**：严格校验 `MType`、`Major`、`DevAddr`、`FCtrl`（方向/ACK/ADR/FOptsLen）、16 位 `FCnt`、`FOpts`、`FPort`/`FRMPayload` 与尾部 4 字节 MIC，全部长度越界检查，解析为零拷贝 `ByteView`。
- **截断 FCnt 安全还原**：把 FHDR 中的 16 位计数器结合高水位还原为 32 位 `FCnt`，正确处理 65536 回绕，并在重放窗口内按“最近纪元”消歧，避免近高水位乱序/重传被误加一个纪元。
- **防重放滑动窗口**：可配置 1–64 位位图窗口，区分 `AcceptedNewHigh / AcceptedOutOfOrder / DuplicateReplay / StaleOutsideWindow`；MIC 核验通过后才提交窗口状态，未认证帧不能污染计数器。
- **转发/服务双 MIC 分离校验（LoRaWAN 1.1）**：线上 4 字节上行 MIC = `CMAC(SNwkSIntKey, B1‖msg)[0:2] ‖ CMAC(FNwkSIntKey, B0‖msg)[0:2]`。库分别提供转发半（`FNwkSIntKey` + B0，fNS 校验转发闸门）与服务半（`SNwkSIntKey` + B1，sNS 服务侧核验，绑定 `ConfFCnt/TxDr/TxCh`）的独立校验与结果位；同时支持 1.0.x 单 MIC（`NwkSKey`/B0 全 4 字节）与 1.1 设备接入 1.0 NS 的互通模式。
- **JoinAccept 降级阻断**：按线长识别 1.0.x（NetID 3 字节布局，总长 17/33）与 1.1（JoinEUI 8 字节布局，总长 22/38），`DowngradeGuard` 以策略下限 + 单调会话版本拒绝任何向旧版本的协商；降级判定先于密码学校验，旧帧即使 MIC 合法也 fail-closed 拒绝。
- **内置密码学**：纯 C++17 实现 FIPS-197 AES-128 与 RFC 4493 AES-CMAC（常量时间比较），以及 LoRaWAN 1.1/1.0 密钥派生（`0x01..0x06` 标签的 AES-ECB 块派生）与 Join/数据 MIC 构造。无任何第三方依赖。

## 目录结构

```
CMakeLists.txt              # 静态库 + 单元测试(CTest) + 示例 CLI
include/lorawan11/
  types.hpp                 # ByteView、Key128/Mic4/Eui64、LE 读写、Status、常量时间比较
  aes.hpp / src/aes.cpp     # AES-128 加密 + RFC4493 CMAC + AES-ECB 单块
  frame.hpp / src/frame.cpp # MHDR/FCtrl/FHDR/ParsedFrame 解析
  fcnt.hpp  / src/fcnt.cpp  # recoverFcnt32 + ReplayWindow 位图防重放
  crypto.hpp / src/crypto.cpp  # B0/B1 块、单/双 MIC、Join MIC、密钥派生
  join.hpp  / src/join.cpp  # JoinAccept 解析、ProtocolVersion、DowngradeGuard
  security.hpp / src/security.cpp  # MacSecurityEngine 端到端流水线
  lorawan11.hpp             # 伞头文件
tests/                      # 自研极简测试框架 + 41 个用例 / 344 项断言
examples/verify_frame.cpp   # 十六进制帧校验 CLI 演示
tools/gen_lora_vectors.sh   # 开发期 OpenSSL 预言机，生成并自检标准向量
```

## 构建与测试

要求 C++17 编译器（clang/g++/MSVC）与 CMake ≥ 3.16；库本身不依赖任何外部库。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure      # 或: cmake --build build --target check
./build/lorawan11_tests                         # 直接运行测试二进制
```

仅构建库（嵌入集成时可只编译 `src/*.cpp` 并把 `include/` 加入包含路径，或链接
`lorawan11::security` 别名目标）：

```bash
cmake -S . -B build -DLORAWAN11_BUILD_TESTS=OFF -DLORAWAN11_BUILD_EXAMPLES=OFF
cmake --build build
```

示例 CLI（向量来自 `tools/gen_lora_vectors.sh` 的 OpenSSL 独立预言机）：

```bash
# LoRaWAN 1.1 双 MIC 帧：消息 40040302010005000148656c6c6f，MIC 7b2ec7cf
./build/lorawan11_verify \
  40040302010005000148656c6c6f7b2ec7cf \
  --fkey 2b7e151628aed2a6abf7158809cf4f3c \
  --skey 000102030405060708090a0b0c0d0e0f --dr 5 --ch 3
# -> forwarding half VALID / service half VALID
```

## 集成用法

```cpp
#include "lorawan11/lorawan11.hpp"
using namespace lorawan11;

MacSecurityEngine engine(/*uplinkWindow=*/32);
const SessionKeys11 keys = deriveSessionKeys11(nwkKey, appKey,
                                               joinNonce24, joinEuiWire, devNonce);
engine.setSessionKeys11(keys);

// frame 为完整 PHYPayload（MHDR..MIC），生命周期覆盖本次调用即可
UplinkOptions opts;  // txDr/txCh/confFcnt 来自网关元数据与 ACK 上下文
SecurityReport report = engine.verifyUplink(frame.data(), frame.size(), opts);
if (!report.ok()) {
    // report.status: ForwardingMicMismatch / ServiceMicMismatch /
    //                 ReplayDetected / StaleFrameCounter / BadMhdr ...
}

// JoinAccept 协商：严格 1.1 策略，先（可选）验 JSIntKey MIC，再做降级守卫
DowngradeGuard guard;  // 默认 minimumVersion = LoRaWAN 1.1, allowDowngrade=false
JoinEvaluation join = engine.processJoinAccept(guard, joinAcceptFrame, &keys.jsIntKey);
if (join.decision == JoinDecision::DowngradeBlocked) { /* 拒绝降级 */ }
```

也可以不使用引擎，直接组合底层组件：`parseDataFrame` → `ReplayWindow::restoreTruncated`
→ `verifyUplinkDualMic`（或 `verifyForwardingMicHalf` / `verifyServiceMicHalf`）
→ `checkAndAccept`；Join 侧使用 `parseJoinAccept` + `DowngradeGuard`。

## 协议实现要点

- **数据 MIC B0（16 字节前缀）**：`49 | Dir | 00 | DevAddr(LE32) | FCnt32(LE32) | 00 | len(msg)(LE16) | 00 00`，`MIC = AES-CMAC(key, B0‖msg)` 的前 4 字节（1.0）。
- **1.1 上行服务块 B1（16 字节）**：`49 | ConfFCnt(LE16) | 00 | TxDr | TxCh | Dir | 00 | DevAddr(LE32) | FCntUp(LE32)`；服务半取 `CMAC(SNwkSIntKey,B1‖msg)[0:2]`，转发半取 `CMAC(FNwkSIntKey,B0‖msg)[0:2]`，按 `S[0:2] ‖ F[0:2]` 拼装线上 MIC。
- **密钥派生（L2 1.1 §6.1.2）**：`AES-128-ECB(rootKey, label ‖ JoinNonce(3,线序) ‖ JoinEUI(8,线序) ‖ DevNonce(LE16) ‖ 00 00)`；标签 `0x01 FNwkSIntKey / 0x02 SNwkSIntKey / 0x03 NwkSEncKey / 0x04 AppSKey(AppKey) / 0x05 JSEncKey / 0x06 JSIntKey`。1.0.x 使用 `label ‖ AppNonce(3) ‖ NetID(3) ‖ DevNonce(2) ‖ 00×7`，`0x01→NwkSKey`、`0x02→AppSKey`（根密钥 AppKey）。
- **降级判定**：版本序 `1.0.2 < 1.0.3 < 1.0.4 < 1.1`；`DowngradeGuard` 维护单调上限，`allowDowngrade=true` 仅用于显式互通模式且不会下调会话下限。
- **线程模型**：`ReplayWindow` / `MacSecurityEngine` 按“每设备每方向一个实例、MAC 处理循环内串行调用”设计，不加锁；跨线程复用需调用方同步。

## 正确性验证

- AES-128 通过 FIPS-197 已知答案向量；AES-CMAC 通过 RFC 4493 的 0/16/40 字节向量。
- LoRaWAN B0/B1/双 MIC 与密钥派生向量由 `tools/gen_lora_vectors.sh` 借助系统 OpenSSL 的 AES 原语独立计算（脚本先自检 RFC 向量），并固化为 C++ 断言。
- 测试覆盖：畸形/截断/方向不一致帧、FOpts 越界；FCnt 回绕、乱序、重复、窗口边界；双 MIC 两半独立/跨密钥不可互换/逐字节篡改；JoinAccept 两种布局与 CFList 基数；降级阻断（含“旧帧 MIC 合法仍拒绝”）；引擎端到端 OTAA→双 MIC 上行→重放过滤链路。

## 任务原文

> 低功耗广域网网络服务器在处理终端上行与入网流程时，需要为 MAC 层引擎开发可嵌入的 C++17 LoRaWAN 1.1 安全核验组件。该机制通过解析 MHDR 与 FHDR 字段、将报文内截断计数器安全还原为 32 位 FCnt 并结合防重放窗口过滤旧帧，同时分离校验转发与服务侧双 MIC，并在 JoinAccept 协商中阻断向旧版本的协议降级。交付内容涵盖零外部依赖的 C++17 头文件与实现、构建配置及针对核心防护逻辑的单元测试。
