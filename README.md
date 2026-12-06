# GPON G.984.3 链路安全引擎（纯 C++17）

面向 ITU-T G.984.3（GPON）TC 层的可嵌入链路安全引擎，供 OLT/ONU 的 GTC 帧收发调度模块调用。
实现覆盖 `PLOAM` 密钥交换与激活状态迁移、30 bit 超级帧计数器（SFC）单调性/回绕/重放校验、
以及 `GEM` 端口载荷的 AES-128-CTR 加解密同步；并在密钥切换完成后清零过期密钥与轮密钥材料。

仅使用 C++17 标准库（无第三方依赖、无异常式协议错误），可直接编入 OLT/ONU 协议栈。

## 任务要求对照

| 需求 | 实现位置 | 验证 |
| --- | --- | --- |
| PLOAM 密钥激活状态迁移（Request_Key → 两段密钥 ×3 冗余 → Key_Switching_Time → 目标超帧激活） | `include/gpon/key_manager.hpp`、`src/key_manager.cpp`、`include/gpon/ploam.hpp` | `tests/test_key_state.cpp`、`tests/test_ploam.cpp`、`tests/test_engine.cpp` |
| 超级帧计数器单调性校验，拦截回绕/重放 | `include/gpon/superframe.hpp`、`src/superframe.cpp` | `tests/test_superframe.cpp`、`tests/test_engine.cpp` |
| GEM 帧 AES-CTR 加解密与计数器同步（SFC+IFC → G.984.3 128 bit 初始计数器块） | `include/gpon/aes.hpp`、`include/gpon/counter.hpp`、`include/gpon/gem_cipher.hpp` | `tests/test_aes.cpp`、`tests/test_counter.cpp` |
| 拦截未授权 GEM 端口注入（Port-ID 授权表 / Encrypted_Port_ID 策略） | `include/gpon/port_policy.hpp`、`src/port_policy.cpp` | `tests/test_port_policy.cpp`、`tests/test_engine.cpp` |
| 密钥切换完成后清零过期密钥材料（密钥字节 + AES 扩展轮密钥） | `SecureKey`、`KeySlot::zeroize()`、`KeyActivationManager::onFrame()` | `tests/test_key_state.cpp`（含两次切换的清零计数） |
| 可被 TC 调度模块调用的统一门面 | `include/gpon/security_engine.hpp` | `examples/gpon_security_demo.cpp` |

## 目录结构

```
include/gpon/
  result.hpp           # GponError / Status / Result<T>（不依赖异常）
  secure.hpp           # SecureKey、抗优化清零、定长比较、hex 工具
  aes.hpp              # FIPS-197 AES（128/192/256）+ NIST SP800-38A CTR
  counter.hpp          # G.984.3 46 bit 计数器复制构造、Ident/SFC 编解码
  superframe.hpp       # SuperframeMonitor：单调/回绕/重放策略
  port_policy.hpp      # GEM Port-ID 授权与明文/加密/阻断策略
  ploam.hpp            # 13 字节 PLOAM 编解码、CRC-8、密钥/切换/端口消息
  key_source.hpp       # KeyGenerator（默认软件熵源 + 确定性测试源）
  key_manager.hpp      # KeySlot（可清零）+ 两寄存器密钥激活状态机 + 片段收集
  gem_cipher.hpp       # 绑定密钥与 (SFC, IFC) 上下文的 GEM 载荷 CTR  cipher
  security_engine.hpp  # GponSecurityEngine 门面（TC 调度入口）
  gpon_security.hpp    #  umbrella 头
src/                   # 上述头文件的实现（随静态库 gpon_security 编译）
tests/                 # 自研极简测试框架 + 30 个测试套件 / 399 项检查
examples/gpon_security_demo.cpp  # OLT↔ONU 全流程仿真与攻击拦截演示
tools/gen_golden_vectors.js      # 用 Node 内置 crypto 生成/核对黄金向量
build.sh               # 配置 + 构建 + ctest 一键脚本
```

## 构建与测试

需要 CMake ≥ 3.16 与支持 C++17 的编译器（已在 Apple Clang 21 / macOS 验证）。

```sh
# 方式一：一键脚本（自动优先使用 /Library/Developer/CommandLineTools 的 ar/ranlib）
./build.sh

# 方式二：标准 CMake
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure

# 直接运行
./build/gpon_security_tests      # 单元/集成测试，全绿时退出码 0
./build/gpon_security_demo       # 协议仿真演示，28 项场景检查
```

无网络、无第三方依赖。测试中的 AES/CTR 向量来自 FIPS-197、NIST SP 800-38A，
以及 `tools/gen_golden_vectors.js`（Node `crypto`）独立生成的 G.984.3 计数器/KAT。

## TC 层集成方式

每个下游 GTC 帧与每个 GEM 帧按如下顺序调用引擎（引擎为单线程、无全局状态）：

```cpp
#include "gpon/gpon_security.hpp"
using namespace gponsec;

EngineConfig config;
config.role = EngineRole::Onu;          // 或 EngineRole::Olt
config.onuId = 7;                       // ONU 本机 ID / OLT 侧对端 ONU 会话 ID
config.keyGenerator = /* 注入硬件 TRNG / FIPS RNG */ defaultKeyGenerator();
GponSecurityEngine sec(config);

sec.provisionPort(0x010, PortSecurity::Encrypted);   // 也可由 Encrypted_Port_ID PLOAM 下发

// 1) 帧头 Ident 中的 30 bit SFC：单调性/重放闸门 + 到点密钥激活
auto frame = sec.beginGtcFrame(identSfc);
if (!frame.ok()) { dropFrame(); return; }           // ReplayDetected/CounterStale/...

// 2) PLOAMd/PLOAMu 13 字节字段：CRC 校验 + 密钥状态机；返回需发送的 PLOAM
auto ploamReplies = sec.handlePloamRaw(ploamField13, PloamDirection::Downstream);
for (const auto& msg : ploamReplies.value()) transmitPloam(ploam::encode(msg));

// 3) 每个 GEM 帧（仅载荷加密，GEM 头不加密）
GemCounterContext ctx = makeGemContext(sfc, gemHeaderByteOffsetFromGtcFrameStart); // IFC=offset/4
auto pt = sec.decryptGemPayload(gemPortId, gemPayload, gemPayloadLen, ctx);
if (!pt.ok()) { /* UnauthorizedPort / NoActiveKey ... */ }
```

OLT 侧发起密钥轮换：

```cpp
auto req = sec.oltStartKeyExchange();                 // Request_Key，发送 3 份
/* 收到 ONU 的 Encryption_Key 两段×3 后，引擎自动在 handlePloam 内组装 shadow key */
auto sw = sec.oltScheduleKeySwitch(currentSfc);       // target = current + lead（默认 8 帧）
/* 发送 Key_Switching_Time 3 份；双方在 target SFC 的帧边界原子切换 */
```

## 协议实现要点

### PLOAM 消息与密钥状态机

- PLOAM 字段固定 13 字节：`ONU-ID(1) | Message-Type(1) | Data(10) | CRC-8(1)`，
  CRC-8 多项式 `x^8+x^2+x+1`（0x07，初值 0，MSB 优先），覆盖前 12 字节。
  `ploam::decode()` 同时给出 `wellFormed` 与 `crcValid`，CRC 错误以 `GponError::CrcMismatch` 拒绝。
- 密钥管理消息（类型常量集中在 `gpon/ploam.hpp`，可按厂商画像重映射）：
  - `Request_Key`（下行，常用类型码 `0x0C`）；
  - `Encryption_Key`（上行）：`Data[0]=Key_Index`（ONU 每生成一把密钥递增，首把为 0），
    `Data[1]=片段号（0=密钥高 8 字节，1=低 8 字节）`，`Data[2..9]=8 字节密钥片`；
    两片各发 3 次，`KeyFragmentCollector` 校验同一 Key_Index 下重复副本完全一致，冲突报 `FragmentConflict`；
  - `Key_Switching_Time`（下行，`0x0D`）：`Data[0]=Key_Index`，`Data[1..4]=目标 SFC（30 bit 大端）`；
    重复副本幂等，ONU 对每份副本回 `Acknowledge`，激活只发生一次；
  - `Encrypted_Port_ID`（下行，`0x0A`）：携带若干 `(Port-ID(12bit), encrypted)` 条目，更新端口策略。
- 状态迁移（`KeyPhase`）：`NoKey → ExchangeOpen → ShadowReady → SwitchScheduled → Active`，
  下一次轮换回到 `ExchangeOpen`。密钥保存在 `active` / `shadow` 两个 `KeySlot` 中；
  `onFrame(sfc)` 在目标 SFC 帧边界把 shadow 提升为 active，先清零旧 active（过期密钥），
  再清零 shadow 残留（密钥字节与 AES 扩展轮密钥一并擦除），并累加 `zeroizationCount()`。

### 超级帧计数器闸门

`SuperframeMonitor` 对 30 bit SFC（模 `2^30`）做校验，策略可配：

- 首值初始化；`sfc == last` → `Replayed`（重放同一 GTC 帧）；
- `sfc > last` 且增量 ≤ `forwardJumpLimit` → `Accepted`（默认容忍整 30 bit 空间内的帧丢失）；
- `sfc < last` 时按模运算求前向步长：`delta = (sfc + 2^30 - last) mod 2^30`，
  若 `delta ≤ wrapTolerance`（默认 64 帧）判定为合法 `AcceptedWrap` 并递增 `wrapEpoch`；
  否则判 `StaleCounter`（回滚/重放）；`strictMonotonic` 或 `acceptWrap=false` 时任何回退判 `WrapAnomaly`。
- 被拒绝的 SFC 不会更新基准值；`GponSecurityEngine::beginGtcFrame()` 把判定映射为
  `ReplayDetected / CounterStale / CounterWrapAnomaly / CounterJumpTooLarge`，TC 层必须丢帧且不得进入加解密。

### GEM / AES-CTR 同步

- 算法为 AES-128-CTR（G.984.3 固定 128 bit 密钥；AES 核心同时支持 192/256），
  仅加密 GEM 载荷，GEM 头与 PLOAM/Ident 等开销不加密。
- 46 bit 同步计数器 `C = (SFC[29..0] << 16) | IFC[15..0]`，
  IFC 在下行 GTC 帧起点清零、每 4 字节递增；GEM 帧的初始计数器块取**该 GEM 头首字节位置的 IFC**
  （`ifcFromByteOffset(offset) = offset / 4`）。
- 按 G.984.3 §12.2（及 US 7853801 对标准构造的复述）：把 46 bit `C` 拼接 3 份得 138 bit，
  删除最高 10 bit，剩余 128 bit 按 MSB 优先打包为 AES 输入计数器块；
  其后每个 16 字节载荷块按 NIST SP 800-38A 对 128 bit 大端计数器 +1。
  OLT 与 ONU 依据相同 SFC 与帧内位置得到相同密钥流；SFC 或 IFC 不一致即解密出乱码（测试覆盖）。
- CTR 对称，`encryptGemPayload` 与 `decryptGemPayload` 共用同一同步路径。

### 未授权端口注入拦截

`GemPortPolicy` 维护 12 bit GEM Port-ID → `Plain/Encrypted/Blocked` 规则表。
任何加解密前先 `checkIngress()`：未配置/已撤销/Blocked 的端口一律返回 `UnauthorizedPort`，
引擎不会接触密钥或计数器；`Encrypted_Port_ID` PLOAM 可动态下发加密使能。

## 攻击拦截行为

| 攻击/异常 | 检测点 | 结果 |
| --- | --- | --- |
| 重放同一 SFC 的下游帧 | `SuperframeMonitor::observe` | `SfcVerdict::Replayed` → `ReplayDetected`，整帧丢弃 |
| 回滚到旧 SFC（非合法回绕） | 模增量窗口 | `StaleCounter` → `CounterStale` |
| 伪造/异常 30 bit 回绕 | wrap 容差/严格模式 | `AcceptedWrap`（合法）或 `WrapAnomaly` |
| 注入未授权 GEM Port-ID | `GemPortPolicy::checkIngress` | `UnauthorizedPort` |
| 伪造/篡改 PLOAM | CRC-8 校验 | `CrcMismatch` |
| 发往其他 ONU-ID 的下行 PLOAM | 寻址过滤（广播 `0xFF` 除外） | 静默忽略，不改变本机状态 |
| 密钥片段重复副本不一致 | `KeyFragmentCollector` | `FragmentConflict` |
| 在目标帧之前/之后误用密钥 | 状态机 `onFrame(target)` | 仅目标 SFC 帧边界切换 |
| 切换后旧密钥残留 | `KeySlot::zeroize` | 密钥字节与轮密钥表清零并计数 |
| 加密端口但尚无活动密钥 | `cryptChecked` | `NoActiveKey` |

## 嵌入与移植说明

- 语言标准：C++17（`-std=c++17`），无编译器扩展、无第三方库；已用 Apple Clang 21 以
  `-Wall -Wextra -Wpedantic` 全量构建零警告。AES 为自带 FIPS-197 实现（S 盒 + 密钥扩展 +
  ShiftRows/SubBytes/MixColumns/AddRoundKey），CTR 计数器为大端递增。
- 错误处理：库 API 返回 `Status` / `Result<T>`，不抛出异常（测试 main 仅兜底），
  适合禁用异常/RTTI 的嵌入式构建；如需要可在 CMake 中对接自有日志/内存分配器。
- 密钥生命周期：`SecureKey` 析构/重置时以 volatile 存储 + 屏障擦除；`KeySlot` 同时擦除
  AES 扩展轮密钥（最多 240 字节）。密钥生成通过 `KeyGenerator` 回调注入，产品集成应替换为
  硬件 TRNG/认证 RNG（默认源仅用 `random_device`+时钟熵，供仿真与测试）。
- 线程模型：引擎实例预期由单一 TC 调度线程驱动；如需跨线程调用，由集成方加锁。
- 数值常数（SFC 位宽、PLOAM 类型码、CRC 多项式、计数器复制规则）集中在头文件，便于对照
  具体 G.984.3 版本或厂商配置调整。

## 参考

- ITU-T G.984.3（G-PON TC 层规范）§8 GTC 帧、§9 PLOAM、§12 Security（12.2 Encryption system、12.3 Data encryption key exchange、12.4 Key switch-over）
- NIST FIPS-197（AES）、NIST SP 800-38A（CTR 模式与黄金向量）
- 公开资料对 G.984.3 计数器构造的复述（46 bit 计数器三份拼接删最高 10 bit）与 PLOAM 解码实例

---

原始任务（种子 README）：

> ITU-T G.984.3（GPON）光接入网传输汇聚层借助 `PLOAM` 密钥切换消息、超级帧计数器与 `GEM` 端口载荷 AES-CTR 加密，防止共享下行广播信道上的窃听与重放伪造。请使用纯 C++17 标准库实现可嵌入 OLT/ONU 协议栈的 GPON 链路安全引擎，供 TC 层帧收发调度模块调用，核心涵盖 `PLOAM` 密钥激活状态迁移、超级帧计数单调性校验与 `GEM` 帧加解密同步机制。引擎需拦截未授权端口注入、超级帧计数器回绕或重放，并在密钥切换完成后清零过期密钥材料。
