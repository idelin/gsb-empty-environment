# zigbee_audit — Zigbee 3.0 (PRO R22) NWK/APS 帧安全核验库

面向楼宇自控 / 智能家居网关安全审计宿主的**零外部依赖、纯 C++17** 核验库。
对原始 Zigbee NWK 帧及其内嵌 APS 帧完成：辅助头解析、AES-CCM\* 验真/解密、
有状态防重放仲裁、Security Level 降级阻断、Extended Nonce 身份绑定，以及
Network Key Sequence Number 与 Trust Center 链路密钥（含默认
`ZigBeeAlliance09`）切换隔离的强制判定。

密码层**不内置 AES**：宿主通过 `AesProvider` 注入 AES-128 单块加密回调
（可接硬件 AES / mbedTLS / OpenSSL）。仓库附带一个头文件级参考实现
`include/zigbee_audit/soft_aes128.hpp`（已通过 FIPS-197 向量），供测试与
没有现成 AES 的宿主直接使用。

## 目录结构

```
include/zigbee_audit/zigbee_audit.hpp   公共 API（类型、解析、CCM*、引擎）
include/zigbee_audit/soft_aes128.hpp     可选的头文件级 AES-128 参考实现
src/ccm_star.cpp                         AES-CCM*、小端编解码、常量时间比较、状态码
src/frame_parser.cpp                     NWK / APS / Auxiliary Header 边界检查解析
src/audit_engine.cpp                     有状态仲裁引擎（计数器/身份/密钥策略）
tests/test_zigbee_audit.cpp              19 个测试用例 / 304 项断言（自带 runner）
tests/frame_factory.hpp                  测试帧工厂（用库自身 CCM* 构造合法/攻击帧）
examples/demo_audit.cpp                  端到端演示（合法帧 + 6 类仲裁场景）
CMakeLists.txt                           CMake 构建（静态库 + 测试 + demo + CTest）
Makefile                                 无 CMake 时的一键直编测试入口
```

## 构建与测试

### CMake（推荐）

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

预期：`100% tests passed`。CMake 同时构建 `zigbee_audit` 静态库、
`zigbee_audit_tests` 与 `zigbee_audit_demo`；`cmake --build build --target check`
可构建并运行 CTest。

> macOS 环境若 `/usr/bin/ar` 是未配置开发者目录的 xcode-select 垫片，
> `CMakeLists.txt` 会在检测到 `/Library/Developer/CommandLineTools/usr/bin/ar`
> 时自动回退；也可显式 `-DCMAKE_AR=$(xcrun --find ar)` 或
> `-DCMAKE_AR=/Library/Developer/CommandLineTools/usr/bin/ar`。

### Makefile（仅需 clang++/g++）

```bash
make test        # 直接编译并运行全部测试
```

### 直接编译

```bash
clang++ -std=c++17 -Wall -Wextra -Wpedantic -Iinclude \
  tests/test_zigbee_audit.cpp \
  src/ccm_star.cpp src/frame_parser.cpp src/audit_engine.cpp \
  -o zigbee_audit_tests
./zigbee_audit_tests
```

演示：

```bash
clang++ -std=c++17 -Iinclude examples/demo_audit.cpp \
  src/ccm_star.cpp src/frame_parser.cpp src/audit_engine.cpp -o demo_audit
./demo_audit
```

## 快速使用

```cpp
#include "zigbee_audit/zigbee_audit.hpp"
#include "zigbee_audit/soft_aes128.hpp"

using namespace zigbee_audit;

AesProvider aes = soft_aes::make_provider();   // 生产环境替换为宿主 AES 回调
AuditEngine engine(aes, AuditPolicy{});        // 默认下限 ENC-MIC-64(level 5)

const Ieee64 device = ieee_from_u64(0x00124B001CC0F29DULL);
engine.register_device(device, /*nwk16=*/0x1234);
engine.add_network_key(/*ksn=*/0, network_key_16bytes);
engine.set_active_network_key_sequence(0);

// 设备完成唯一 Trust Center 链路密钥协商后：
// engine.complete_link_key_negotiation(device, unique_link_key, 0x1234);

AuditReport report = engine.audit(raw_nwk_frame, frame_len);
if (report.ok()) {
    // report.aps_plaintext 即解密后的 APS ASDU（ZCL 负载）
} else {
    // report.status 为稳定枚举；report.failed_layer 指示 NWK/APS；
    // report.detail 含人类可读判因（计数器值、地址、KSN 等）
}
```

核心无状态密码接口也可单独使用：`parse_nwk_header` / `parse_aps_header` /
`parse_aux_header` / `ccm_star_seal` / `ccm_star_open`（见头文件注释）。

## 协议实现要点（Zigbee PRO R22）

**Auxiliary Header**（小端多字节）：

| 字段 | 长度 | 说明 |
| --- | --- | --- |
| Security Control | 1 | bit0..2 Security Level；bit3..4 Key Identifier；bit5 Extended Nonce；bit6..7 保留 |
| Frame Counter | 4 | 小端 `uint32` |
| Source IEEE | 0/8 | Extended Nonce=1 时存在，8 字节按线上传输顺序（LSB first） |
| Key Sequence Number | 0/1 | `KsnRule::Auto`（默认）下 Key ID=NetworkKey(0x01) 时存在；可设 `Always`/`Never` |

**Security Level → CCM\* 参数**（支持原始字段 0..7；7 为保留值，明确返回
`UnsupportedSecurityLevel`）：

| Level | 策略 | MIC 长度 M | 负载加密 |
| --- | --- | --- | --- |
| 0 | None | 0（CCM\* 无安全透传） | 否 |
| 1 / 2 / 3 | MIC-32 / MIC-64 / MIC-128 | 4 / 8 / 16 | 否（明文 + MIC） |
| 4 / 5 / 6 | ENC-MIC-32 / ENC-MIC-64 / ENC-MIC-128 | 4 / 8 / 16 | 是（CTR） |
| 7 | Reserved | — | 拒绝 |

**CCM\* 构造**：

- Nonce 固定 13 字节：`Sender IEEE(8) || Frame Counter 小端(4) || Security Control(1)`，
  CCM 参数 `L=2`（B0/计数器块长度字段为 2 字节大端，flags 低 3 位 `L'=1`）。
- NWK 核验时，Nonce 末字节的 Security Level 按策略
  `AuditPolicy::effective_nwk_level` 覆写（`apply_effective_level` 保留
  Key ID / Extended Nonce / 保留位），使未认证的等级位不能决定核验域，
  防止明文篡改/降级引导弱参数；APS 同理使用 `effective_aps_level`。
- AAD 范围 = **该层帧头 + 完整 Auxiliary Header**：NWK 为
  `frame[0 .. nwk.aux.end_offset)`（NWK 固定头、多播/源路由选项与 NWK Aux）；
  APS 为 `aps_frame[0 .. aps.aux.end_offset)`（APS 头与 APS Aux）。
  受保护负载为层内剩余字节（密文/明文 + 末尾 MIC）。
- CBC-MAC 按 RFC 3610/CCM\* 分块（AAD 带 2 字节大端长度前缀并零填充）；
  线上 MIC = CBC-MAC 截断 M 字节 `XOR AES-128(A0)`；MIC 比对使用
  `constant_time_equal` 常量时间 OR 累积。
- 已用 Node.js `crypto`（OpenSSL `aes-128-ccm`，13 字节 IV ⇒ L=2）生成的
  8 组独立 KAT 向量交叉验证密封结果（密文与 MIC 逐字节一致），参考 AES 通过
  FIPS-197 AES-128 向量。

**双层处理顺序**：解析 NWK → 等级下限 → 发送方身份绑定 → NWK 计数器仲裁 →
NWK 密钥/KSN 选择 → NWK CCM\* 开放（AAD=NWK 头+NWK Aux）→ **仅在 MIC 通过后**
提交 NWK 高水位 → 解密得到内嵌 APS 帧 → 解析 APS 头/Aux → APS 身份一致性 →
APS 计数器仲裁 → APS 密钥选择 → APS CCM\* 开放（AAD=APS 头+APS Aux）→
提交 APS 状态并输出 APS ASDU。任一层失败即返回对应 `Status`，且**失败不推进
任何计数器/密钥状态**。

## 有状态仲裁策略

- **独立高水位**：每个 IEEE 设备在 `Layer::Nwk` 与 `Layer::Aps` 各维护独立
  32 位 Frame Counter（另有按设备的 16 位 NWK 地址绑定）。
- **重放拒绝**：`FC <= last_seen`（含完全相同帧）返回 `ReplayFrameCounter`。
- **饱和锁**：合法帧出现 `FC=0xFFFFFFFF` 并通过验真后，该设备该层立即置
  `saturated_locked`；此后任何计数器（含回绕到 `0x00000000` 或重发最大值）
  一律返回 `CounterSaturatedLocked`。伪造的 `0xFFFFFFFF` 帧（MIC 失败）不会
  上锁。可通过 `AuditPolicy::lock_counter_on_saturation` 关闭。
- **等级降级**：线上 `Security Level < policy.min_*_level`（默认 5）在密码学
  之前返回 `SecurityLevelDowngrade`，覆盖被改成 `0x00` 或 MIC-32 冒充 MIC-64
  的帧；策略也可配置为 `min=2`（MIC-64 类）并配合 `effective_*_level`。
- **Extended Nonce 地址冒用**：NWK Aux 声称的 IEEE 必须与 NWK 16 位源地址在
  注册表中的绑定一致（`SenderIdentityMismatch`）；APS Aux 的 IEEE 必须等于
  NWK 已认证发送方（`ApsSourceAddressMismatch`）；Extended Nonce 缺失时按
  NWK 16 位地址解析 IEEE，未知发送方在 `allow_unknown_senders=false` 时返回
  `UnknownSender`。
- **Key Sequence Number**：NWK（及 Key ID=1 的 APS）按 KSN 从网络密钥环取钥；
  未配置的序号返回 `UnknownKeySequence`；`enforce_active_nwk_key_sequence=true`
  时非活跃 KSN（如密钥切换后的旧序号 0 vs 活跃 1）返回 `StaleKeySequence`。
- **Trust Center 链路密钥隔离**：引擎初始持有全局默认密钥
  `ZigBeeAlliance09`（`kDefaultTcLinkKey`，即 ASCII 16 字节），用于入网引导
  窗口；`complete_link_key_negotiation(peer, unique_key)` 后，该 peer 的 APS
  帧若用默认密钥验真（引擎会用唯一密钥主验、再用默认密钥做诊断判因），返回
  `DefaultTcKeyBlocked`；用协商唯一密钥则正常通过。未协商的其他 peer 仍可使用
  默认引导密钥（按 peer 隔离）；`set_default_tc_key_blocked_globally(true)`
  可全局封禁默认密钥。

## 判定码（`zigbee_audit::Status`）

`Ok`；解析/输入类：`InvalidArgument`、`AesProviderMissing`、`BufferTooSmall`、
`TruncatedFrame`、`MalformedFrameControl`、`AuxHeaderTruncated`、
`SecurityHeaderMissing`、`SecurityNotEnabled`、`ApsParseError`；
策略/密码类：`UnsupportedSecurityLevel`、`UnsupportedKeyIdentifier`、
`SecurityLevelDowngrade`、`MicVerificationFailed`；
仲裁类：`ReplayFrameCounter`、`CounterSaturatedLocked`、`UnknownSender`、
`SenderIdentityMismatch`、`ApsSourceAddressMismatch`、`UnknownKeySequence`、
`StaleKeySequence`、`DefaultTcKeyBlocked`、`LinkKeyNotProvisioned`、
`InternalError`。`status_name()` / `status_description()` 提供稳定字符串。

## 测试覆盖（`tests/test_zigbee_audit.cpp`）

- AES-128 FIPS-197 已知答案；8 组 CCM\* 独立预言机 KAT；Level 0..6 往返与
  MIC/密文篡改；Level 7 与缺失回调。
- Aux/NWK/APS 解析布局、小端字段、KSN 规则、截断与空指针边界。
- 合法**双层 CCM\* 帧**端到端接受，并校验解密出的 NWK 负载等于原 APS 帧、
  APS ASDU 等于应用负载、双层高水位正确推进。
- 攻击场景：外层 NWK MIC 篡改、NWK 保护字节翻转、内层 APS MIC 篡改（外层仍
  合法）；相同帧/旧计数器重放、NWK 与 APS 计数器独立、跨层重放归属；
  `0xFFFFFFFF` 饱和锁定与回绕阻断、坏 MIC 最大值不上锁；
  Level 0/MIC-32 降级（合法弱帧与改字节两种构造）、MIC-64 策略下限；
  NWK/APS Extended Nonce IEEE 冒用与无 Extended Nonce 注册表回退；
  旧/未知 KSN 拦截与活跃 KSN 放行；默认 TC 密钥在唯一链路密钥协商前后的
  放行/拦截、按 peer 隔离与全局封禁；畸形帧与无 AES 回调；计数器重置。
- NWK 有效等级覆写对 Nonce 核验域的绑定（归一化帧通过、未归一化弱等级帧
  MIC 失败）。

运行结果：**19 个用例、304 项断言全部通过**（`make test` 与 CTest 均验证）。

## 嵌入说明

- 仅依赖 C++17 标准库；公共 API 为 `noexcept` 并以 `Status` 返回错误，核心
  解析/密码路径不抛异常（测试工厂与参考 AES 除外）。
- AES 以函数指针 + `void* context` 注入，便于对接网关已有的硬件/密码库；
  库本身不实现 AES、不持久化密钥，密钥与设备表由宿主管理。
- 设备/密钥表为小规模线性容器（`std::vector`），适合单网关审计面；
  `AuditEngine` 非线程安全，多线程采集应外部串行化或每线程独立实例。
- 构建产物为静态库 `zigbee_audit`，可直接链接进网关守护进程；头文件
  `include/zigbee_audit/zigbee_audit.hpp` 为唯一必需公共头
  （`soft_aes128.hpp` 仅在需要参考 AES 时包含）。

## 需求追溯

| 任务要求 | 实现 | 测试 |
| --- | --- | --- |
| 小端解码 NWK 头与 Auxiliary Header | `src/frame_parser.cpp` `parse_nwk_header/parse_aux_header` | 用例 6/7 |
| 内嵌 APS 头及可选 APS Aux 解析 | `parse_aps_header` + 引擎双层流程 | 用例 7/8 |
| 宿主注入 AES-128 回调的规范 AES-CCM\* | `src/ccm_star.cpp` + `AesProvider` | 用例 1/2/3/4 |
| Security Level 0..7，MIC-32/64/128 | `mic_length_for_level`/`level_encrypts_payload` | 用例 2/3/4/13 |
| 13 字节 Nonce 与 NWK 有效等级覆写 | `ccm_build_nonce13`/`apply_effective_level` + 引擎 | 用例 5/14 |
| AAD 组装与常量时间 MIC 比对 | `compute_wire_mic`/`constant_time_equal` | 用例 2/10 |
| 每 IEEE 设备 NWK/APS 独立 32 位高水位 | `AuditEngine::DeviceState::nwk/aps` | 用例 8/9/19 |
| `FC <= last_seen` 重放拒绝 | `verify_nwk_layer/verify_aps_layer` | 用例 9/11 |
| `0xFFFFFFFF` 饱和锁定禁回绕 | `LayerCounterState::saturated_locked` | 用例 12 |
| 等级降级阻断 | `AuditPolicy::min_*_level` | 用例 13 |
| Extended Nonce 地址冒用阻断 | IEEE↔NWK16 绑定 + NWK/APS 一致性 | 用例 15 |
| 活跃 KSN 与旧 KSN 拦截 | 网络密钥环 + `active_nwk_key_seq_` | 用例 16 |
| 默认 TC 密钥 `ZigBeeAlliance09` 与协商后隔离 | `kDefaultTcLinkKey` + 链路密钥状态机 | 用例 17 |
| 纯 C++17 头文件/源码/CMake/测试集 | `include/`、`src/`、`CMakeLists.txt`、`tests/` | `ctest` / `make test` |

## 许可

MIT（源文件头含 SPDX 标识）。
