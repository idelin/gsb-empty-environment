# CANsec 帧校验与状态管理库（C++17）

面向下一代车载中央计算网关的可嵌入 CANsec（CiA 613-2 数据平面理念）RX/TX 库：
对 CAN XL（载荷 ≤ 2048 字节）关键域控帧提供密码学认证、AAD 通道绑定、
SCI 维度滑动窗口抗重放、PN 耗尽锁定与显式 AN 轮换，以及严格的长度边界校验。

纯 C++17 标准库实现，**零外部依赖**；内置一份经过已知向量验证的 AES-128/192/256-GCM，
同时定义 `Aead` 接口供宿主注入平台/硬件 AEAD（CommonCrypto、CryptoKit、mbedTLS 等）。

## 目录结构

- `include/cansec/cansec.hpp` — 全部公共 API：线格式常量、`FrameMeta`/`CanSecHeader`、
  `PolicyTable`、`ReplayWindow`、`SaConfig`/`SecureAssociation`、`Aead`/`AesGcmAead`、
  `CanSecProcessor`（RX）、`CanSecSealer`（TX）、告警与结果类型。
- `src/cansec.cpp` — 头部编解码、规范 AAD/nonce、滑动位图窗口、策略表、处理器与封包器。
- `src/aes_gcm.cpp` — 自研 AES 核心 + GCM（CTR + GHASH）与 `AesGcmAead`。
- `tests/test_cansec.cpp` — 自包含测试（无第三方框架），379 项检查。
- `examples/gateway_demo.cpp` — 网关攻击链场景演示。
- `Makefile` / `CMakeLists.txt` — 构建与测试入口。

## 线格式约定

CAN XL 帧元数据：`PriorityID`（11 bit）、`SDT`（8 bit，CANsec 保护帧固定标识，
本库默认 `0xC5`，可用 `CanSecProcessor::setCanSecSdt` / `CanSecSealer` 构造参数对齐
CiA 611-1/613-2 的实际分配值）、`VCID`（8 bit）、`AF`（32 bit）、`DLC`（11 bit 原始字段，
实际载荷字节数 = `DLC + 1`，范围 1..2048）。

CAN XL 数据场（即传入库的 payload）布局，全部多字节整数大端：

| 偏移 | 长度 | 字段 | 说明 |
|---:|---:|---|---|
| 0 | 1 | 版本 + 密码套件位域 | 高 4 bit 版本（=1）；低 4 bit 套件：1=AES-128-GCM，2=AES-256-GCM，3=AES-192-GCM，`0xF`=调用方注入 AEAD |
| 1 | 1 | 标志 + CipherMode | bit7=`SC` 安全通道存在标志（保护路径必须为 1）；bit6..4 模式：1=`AUTH-ONLY`，2=`AUTH-ENC`；其余保留 0 |
| 2..3 | 2 | 保留 | 置 0（仍在 AAD 覆盖范围内） |
| 4..7 | 4 | `SCI` | Secure Channel Identifier |
| 8..11 | 4 | `PN` | Packet Number；合法区间 1..`0xFFFFFFFE`，`0xFFFFFFFF` 为耗尽阈值，`0` 永久拒绝 |
| 12..15 | 4 | `AN` | Association Number（SA 密钥代次，轮换后递增） |
| 16..19 | 4 | 保留 | 置 0（仍在 AAD 覆盖范围内） |
| 20.. | N | 保护中间段 | `AUTH-ONLY`：明文 SDU；`AUTH-ENC`：与 SDU 等长的密文 |
| 末尾 | 16 | `AuthTag` | AEAD 128 bit 标签 |

定长安全头 `CANSEC_HEADER_SIZE = 20`，标签 `CANSEC_TAG_SIZE = 16`，故最小 CANsec 载荷为
36 字节（空 SDU）；最大 SDU 为 `2048 - 20 - 16 = 2012` 字节。

**AAD 完整绑定**（`buildBindingAad`）：

```
"CSEC" | PriorityID(u16BE, 11bit) | SDT(u8) | VCID(u8) | AF(u32BE) | DLC(u16BE, 11bit) | CANsecHeader(20B)
```

`AUTH-ONLY` 下 SDU 虽以明文传输，但会追加到 AEAD 的 AAD 中（AES-GCM 空明文即 GMAC），
因此载荷篡改同样导致标签失败。AEAD nonce 派生为 `每 SA 64-bit salt || PN(u32BE)`（12 字节）；
PN 在同一密钥代次内不重复，而 PN 到顶即锁 SA 并强制换钥换 salt，杜绝 nonce 复用。

## 安全不变量与拦截策略

1. **防剥离与通道绑定**：策略表按精确 `(VCID, PriorityID, AF)` 启用 CANsec 规则，
   规则含 `minMode` 安全等级（`AuthOnly=1 < AuthEnc=2`）与可选 `pinSci`。
   - `SDT != CANsec 标识` → `PlaintextDowngrade` 并产生降级告警（不解析载荷）。
   - 头中 `CipherMode < rule.minMode`（如要求 AUTH-ENC 却收到 AUTH-ONLY）→ `ModeDowngrade` 告警。
   - 策略可钉死 `requiredSci`，SCI 不符 → `SciPolicyMismatch`；头中 `AN` 与当前 SA 不符 → `StaleAssociation`。
   - 未在策略表中的元组返回 `Bypassed`，由网关按普通帧转发。
2. **AAD 完整绑定**：元数据五元组 + 整个安全头进入 AAD，跨 VCID/PriorityID/AF 嫁接
   载荷与标签必然 `AuthFailed`；SCI/PN/模式/保留位被篡改同样失败。标签比较为常量时间。
3. **抗重放滑动窗口与耗尽保护**：每个 SCI 一个 `ReplayWindow`（默认 64，可配 1..1024），
   位图记录最高已认证 PN 之下的窗口；`check()` 非变更、`commit()` 仅在 AEAD 成功后执行。
   拒绝 `PN==0`（`PnZero`）、窗口内重复（`PnDuplicate`）、低于下界的旧帧（`PnOutOfWindow`）。
   PN 达到 `0xFFFFFFFF` 且认证通过后该 SA 置锁定（`SaExhaustedLocked`），
   后续任何帧一律拒绝；只有 `rotateSa(sci, {新 AN, 新密钥, 新 salt, ...})` 重置窗口并清锁后恢复。
4. **长度边界**：先校验元数据位宽，再要求 `payload.length >= 20 + 16`，
   并校验 `length == DLC + 1`；所有头部/标签切片均在边界检查之后以字节方式解析，
   不存在对齐假设或越界读（已通过 ASan+UBSan 与逐字节变异测试）。

## 构建与测试（macOS，Apple clang / clang++，C++17）

```bash
make test      # 严格警告(-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion)构建并运行全部测试
make san       # AddressSanitizer + UndefinedBehaviorSanitizer 构建并运行
make demo      # 编译并运行 examples/gateway_demo.cpp 攻击链演示
make clean
```

或使用 CMake：

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/cansec_demo
```

验证现状：`379 checks, 0 failures`；ASan/UBSan 无报告；内置 GCM 通过 NIST 经典向量
（零密钥/零 IV 空明文与 16 字节明文）以及用 Node.js crypto 独立生成的
AES-128/192/256-GCM（含 AAD）参考向量；`-Werror` 严格编译通过。

> 沙箱环境备注：若 CMake 静态库归档调用到失效的 `/usr/bin/ar` xcode-select 垫片，
> 可在配置前 `export PATH=/Library/Developer/CommandLineTools/usr/bin:$PATH`
> （或在正常 macOS 上执行 `sudo xcode-select --switch /Library/Developer/CommandLineTools`）。
> 直接用 `make` 走编译器驱动链接，不依赖 `ar`。

## 集成快速上手

```cpp
#include "cansec/cansec.hpp"
using namespace cansec;

PolicyTable policy;
PolicyRule rule;
rule.vcid = 10;
rule.priorityId = 0x123;
rule.af = 0xAABBCCDD;
rule.minMode = CipherMode::AuthEnc;   // 关键域控要求加密认证
rule.pinSci = true;
rule.requiredSci = 1;                 // 可选：通道号策略绑定
policy.upsert(rule);

AesGcmAead aead;                      // 或自定义 Aead 实现
CanSecProcessor rx(policy, aead,
    [](const Alarm& alarm) { /* 对接诊断/DTC/降级告警 */ });

SaConfig sa;
sa.sci = 1;
sa.an = 1;
sa.suite = CipherSuite::Aes128Gcm;     // 须与 key 长度一致：16/24/32
sa.key = { /* 16 字节密钥，由宿主密钥管理提供 */ };
sa.salt = {0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08}; // 每 SA 唯一
sa.windowWidth = 64;
rx.installSa(sa);

FrameMeta meta{0x123, CANSEC_SDT_DEFAULT, 10, 0xAABBCCDD,
               static_cast<uint16_t>(payload.size() - 1)};
VerifyResult result = rx.verify(meta, payload.data(), payload.size());

if (result.accepted) {
    // result.plaintext：AUTH-ENC 为解密 SDU；AUTH-ONLY 为原样明文 SDU
    forwardToDomainController(result.plaintext);
} else if (result.bypassed) {
    forwardRawFrame(meta, payload);     // 非策略保护元组
} else {
    handleSecurityFailure(result.code, rx.alarms());
}
```

发送侧：

```cpp
CanSecSealer tx(aead, sa);
auto frame = tx.seal(meta, sdu, CipherMode::AuthEnc);       // 自动分配 PN=1,2,...
// 或 tx.sealAtPn(meta, sdu, mode, pn) 显式指定 PN
canXlSend(frame.meta, frame.payload);                      // frame.meta.dlc 已按总长填好
```

PN 耗尽后的显式轮换（新 AN + 新密钥 + 新 salt）：

```cpp
SaConfig next = sa;
next.an = 2;
next.suite = CipherSuite::Aes256Gcm;
next.key = newKey32;
next.salt = newSalt;
rx.rotateSa(1, next);   // 清锁定、重置位图与最高 PN
tx.rotate(next);
```

注入外部 AEAD：实现 `cansec::Aead` 的 `seal/open`（12 字节 nonce、16 字节标签、
语义同 AES-GCM），把实例传给 `CanSecProcessor`/`CanSecSealer`，并将 `SaConfig::suite`
设为 `CipherSuite::CustomAead`；此时只需编译 `src/cansec.cpp`。测试中的 `ToyAead`
演示了该接缝（仅为测试双工，不具密码学安全性）。

## 测试覆盖映射

| 要求场景 | 测试 |
|---|---|
| 跨 VCID/PriorityID/AF 嫁接拦截 | `test_cross_vcid_graft`、`test_sci_confusion_and_pin`、`test_injected_aead_seam` |
| 明文降级拒收（SDT 剥离 + 模式降级） | `test_plaintext_downgrade` |
| 滑动窗口乱序与重放检测（W=8 边界 + 默认 W=64 边界 + W=1 单元） | `test_sliding_window_and_replay` |
| PN 耗尽锁定及 SA 轮换（含旧 AN 拒收） | `test_pn_exhaustion_and_rotation` |
| 长度边界/截断/越界安全 | `test_length_boundaries`、`test_single_byte_mutation_never_accepted`（配合 ASan/UBSan） |
| 密码学正确性 | `test_crypto_known_vectors`（NIST + Node 参考向量、篡改/错钥） |
| 双模式端到端 | `test_end_to_end_modes` |

## 嵌入注意事项

- 库本身不做密钥协商/分发（与 CiA 613-2 一致，密钥管理由宿主/车载 PKI 负责）；
  `installSa`/`rotateSa` 是密钥与 AN 生命周期的入口，建议轮换时原子切换并保留必要的
  旧 SA 宽限期策略由宿主决定（当前库在 AN 不匹配时拒收旧代次帧）。
- `CanSecProcessor` 与 `CanSecSealer` 非线程安全；典型网关为单 RX 线程顺序处理，
  多线程部署请在外部串行化对同一 SCI 状态的访问。
- `VerifyResult::rule` 指向 `PolicyTable` 内部条目，使用期间不要修改/销毁策略表。
- 内置 `AesGcmAead` 使用查表式 AES，功能正确但不保证抗时序/缓存侧信道；
  高安全等级量产配置建议注入平台恒定时间/硬件加速 AEAD。
- 告警同时进入 `CanSecProcessor::alarms()` 日志与构造时传入的 `AlarmSink` 回调，
  可直接映射网关安全事件、DTC 与降级告警（HMI/网关路由策略）。
