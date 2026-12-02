# SecOC-C++17 车规 CAN-FD 安全通信核验库

纯 C++17、零外部依赖的 AUTOSAR SecOC（Secure Onboard Communication）接收端核验库，面向车载 CAN-FD 网关/安全通信宿主，完成：

- Secured I-PDU（最长 64 字节）非字节对齐位级解包，支持大端（MSB-first）/小端（LSB-first）比特序；
- 按配置的 `Trip / Reset / Message` 分段重构完整 64 位 Freshness Value，覆盖当前 Reset 周期直接拼接、Message Counter 低位回绕进位、`MaxDelta` 范围内有限向后探测；
- 按 `DataID || AuthenticPayload || FullFreshnessValue`（位对齐零填充）拼接待认证数据，调用注入的 AES-CMAC 回调，按位比对最高 `AuthInfoTxLength` 位截断 MAC；
- 严格认证状态机：仅截断 MAC 通过才提交已认证 FV 缓存；单帧 CMAC 探测次数硬上限 `VerifyAttempts`；探测过程不落盘、失败即等效回滚；
- Sync Message 的 Trip/Reset 单调门，拒绝旧 Trip 或旧 Reset 周期的滞后同步报文；
- 可选的零依赖 AES-128-CMAC 头实现（通过 RFC 4493 全部已知向量），便于端到端验证与直接集成。

## 任务要求覆盖矩阵

| 任务要求 | 实现位置 | 覆盖测试 |
| --- | --- | --- |
| 配置文件按 Data ID（16 位）定义精确位布局、两种比特序、Payload/FV/MAC 位长、FV 三段位宽 | `include/secoc/config.hpp`、`src/config.cpp`、`config/secoc_example.conf` | `test_config_parser`、`test_example_config_file_loads` |
| 非字节对齐截断 FV/MAC 位级解包（移位/跨字节正确） | `include/secoc/bitstream.hpp`、`src/frame_codec.cpp` | `test_bitreader_*_hand_vectors`、`test_bitstream_sequence_roundtrip_both_orders`、`test_big_endian_layout_hand_computed_bytes`、`test_little_endian_layout_odd_bit_length_padding` |
| FV 候选重构：当前周期直接拼接 | `src/freshness.cpp` `buildFvCandidates` | 全部端到端 happy-path 用例（`candidatesTried == 1`） |
| Message Counter 低位回绕进位（含跨 Reset 段边界） | `src/freshness.cpp`、`include/secoc/freshness.hpp` | `test_message_counter_wrap_carry`、`test_wrap_carry_across_reset_segment_boundary` |
| `MaxDelta` 范围内有限向后探测 | `src/freshness.cpp` | `test_backward_probe_within_max_delta`（4 次命中 / 预算 3 失败 / MaxDelta=1 不生成候选） |
| `DataID || AuthenticPayload || FullFreshnessValue` 拼接与位对齐零填充 | `src/frame_codec.cpp` `buildMacMessage` | `test_end_to_end_*`、`test_little_endian_layout_odd_bit_length_padding` |
| 注入 AES-CMAC 回调并比对最高 `AuthInfoTxLength` 位 | `include/secoc/cmac.hpp`、`src/receiver.cpp` | `test_truncated_mac_top_bits`、`test_end_to_end_big_endian_24bit_mac`、`test_end_to_end_little_endian_32bit_mac`、`test_corrupted_mac_or_fv_rejected` |
| 单帧探测不超过 `VerifyAttempts`；MAC 失败不更新本地计数器 | `src/receiver.cpp` | `test_verify_attempts_hard_cap`、`test_corrupted_mac_or_fv_rejected` |
| 伪造高 FV 不污染本地状态且不造成永久失步 | `src/receiver.cpp` 提交门 | `test_forged_high_fv_does_not_pollute_state`（攻击后缓存不变，后续合法帧恢复） |
| 拒绝旧 Trip / 旧 Reset 周期 Sync 报文 | `src/freshness.cpp` `evaluateSync`、`src/receiver.cpp` `ingestSync` | `test_stale_sync_messages_rejected`、`test_sync_unknown_data_id` |
| 重放防护（MAC 合法但 FV 重复） | `replayGate` 高水位门 | `test_replay_gate` |
| 零依赖 C++17 源码/头文件/构建/单元测试 | `include/`、`src/`、`CMakeLists.txt`、`Makefile`、`tests/secoc_test.cpp` | 23 个测试组、561 项检查全部通过；ASan+UBSan 无诊断 |

## 目录结构

```
include/secoc/
  bitstream.hpp     位流读写（BigEndian/MSB-first、LittleEndian/LSB-first）、BitSequence、常量时间比较
  cmac.hpp          注入式 CMAC 回调契约、截断 MAC 最高位提取
  config.hpp        DataIdConfig / SecOcConfig 配置模型与校验
  freshness.hpp     FvSegments 分段编解码、Sync 单调判定、候选 FV 生成
  frame_codec.hpp    帧布局、位级提取、MAC 预拼接、帧打包与参考发送器
  receiver.hpp      SecOcReceiver 核验状态机、VerifyResult、运行时状态
  aes_cmac.hpp      可选：header-only AES-128-CMAC（RFC 4493）回调适配器
src/
  config.cpp        零依赖 INI 风格配置解析器与 fail-closed 校验
  freshness.cpp     FV 分段运算、Sync 门、候选枚举
  frame_codec.cpp   解包/打包/MAC 消息构造/参考发送
  receiver.cpp      逐候选 MAC 核验、预算、提交门、Sync 摄入
tests/secoc_test.cpp  全量单元测试（自带迷你断言框架，无外部测试依赖）
examples/secoc_demo.cpp  端到端场景演示（Sync→正常→回绕→伪造→重放→恢复）
config/secoc_example.conf  三个 Data ID 的示例配置（两种比特序、非对齐长度）
CMakeLists.txt      CMake 构建（静态库 secoc + secoc_tests + secoc_demo + CTest）
Makefile            无 CMake 环境的零配置构建（make test / make demo）
```

## 快速开始

要求：C++17 编译器（已用 Apple clang 21 / arm64 验证）、`make` 或 CMake ≥ 3.16。无任何第三方依赖。

```bash
# 方式一：Makefile（直接用 clang++/g++，不经过 ar）
make test      # 构建并运行 561 项检查的单元测试
make demo      # 构建并运行端到端演示（加载 config/secoc_example.conf）
make           # 同时构建测试与演示
make clean

# 方式二：CMake + CTest
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/secoc_demo config/secoc_example.conf
```

说明：在 macOS 镜像中 `/usr/bin/ar`、`/usr/bin/ranlib` 可能是未配置开发者目录的 xcode-select 垫片；`CMakeLists.txt` 会在检测到 `/Library/Developer/CommandLineTools/usr/bin/ar` 时自动把归档工具重定向到真实 CLT 二进制。Makefile 路径直接编译链接对象，不使用 `ar`，不受该问题影响。

Sanitizer 验证（可选）：

```bash
make BUILD_DIR=build-san OPT="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer" all
ASAN_OPTIONS=detect_leaks=0 ./build-san/secoc_tests
ASAN_OPTIONS=detect_leaks=0 ./build-san/secoc_demo config/secoc_example.conf
```

## 配置文件语法

INI 风格，UTF-8 文本；`#` 或 `;` 起始的整行（或值后的行内注释）被忽略；整数支持十进制与 `0x` 十六进制。每个 `[DataId ...]` 段定义一个 16 位 Data ID，段头可写 `[DataId 0x0100]`、`[DataId=256]` 或 `[DataId:768]`。

| 键 | 含义 | 约束/示例 |
| --- | --- | --- |
| `BitOrder` | 帧位打包比特序 | `BigEndian`（MSB-first）/ `LittleEndian`（LSB-first），别名 `MSB`/`LSB` |
| `PayloadBits` | Secured Payload 位长 | ≥0；与其余字段合计 ≤ 512（64 字节） |
| `AuthInfoTxLength` | 截断 MAC 位长（取完整 CMAC 最高位） | 1..64；示例 24/32 |
| `FreshnessValueTxLength` | 截断 FV 位长（完整 FV 最低位） | 1..32，且 ≤ `MessageCounterBits`；示例 8/12/16 |
| `TripCounterBits` | Trip（同步）计数器位宽 | 与下两项之和 = 64，各项非零 |
| `ResetCounterBits` | Reset 计数器位宽 | 同上 |
| `MessageCounterBits` | Message 计数器位宽 | 同上 |
| `VerifyAttempts` | 单帧 CMAC 探测次数硬上限 | ≥1（默认 8） |
| `MaxDelta` | 向后探测的低位块数上限 | 0..64（默认 8） |
| `CmacFullLength` | 注入回调输出的完整 MAC 字节数 | 1..64，且 `×8 ≥ AuthInfoTxLength`；AES-128-CMAC=16 |
| `ReplayGate` | 高水位防重放门 | `true`/`false`（默认 true） |

未知键、非法枚举、段宽和不为 64、布局超 512 位、重复 Data ID 等均返回带行号的错误并拒绝加载（fail-closed）。也可以不使用文件，直接通过 `SecOcConfig::add(DataIdConfig)` 编程注册。

## 线帧位布局与比特序语义

Secured I-PDU 从 CAN-FD 帧首比特起按顺序紧密排列三个字段，字段边界允许落在任意比特位置：

```
bit offset: 0                 payloadBits        +fvTx            +macTx
            +-------------------+------------------+----------------+
            | Secured Payload   | Truncated FV     | Truncated MAC  |
            | payloadBits       | fvTx bits        | macTx bits     |
            +-------------------+------------------+----------------+
```

- `BigEndian`：线性位序号 `p` 映射到 `frame[p/8]` 的掩码 `0x80 >> (p%8)`；n 位整数按最高位先发送装配（`value = (value<<1)|bit`）。字节对齐字段即标准大端字节序。
- `LittleEndian`：`p` 映射到掩码 `0x01 << (p%8)`；n 位整数按最低位先发送装配（`value |= bit << k`），即 Intel 风格线性位打包。

两种序都保证“同序打包/解包”对整数无损；测试 `test_big_endian_layout_hand_computed_bytes` 对 `Payload=40bit、FV=0xABC@bit40、MAC=0x123456@bit52` 给出逐字节手算结果：

```
DE AD BE EF 42 | AB C1 | 23 45 | 60(末字节低4位零填充)
```

## 64 位新鲜度值与候选重构

完整 FV 是一个 64 位无符号整数，按 MSB→LSB 分段（与 AUTOSAR 多计数器方案的层级一致：Trip 为按行程同步的最慢计数器，Reset 在复位周期跃迁并重启 Message，Message 每帧自增）：

```
FV = [ TripCounter : tripBits ][ ResetCounter : resetBits ][ MessageCounter : messageBits ]
```

线上传送的截断 FV 是完整 FV 的最低 `FreshnessValueTxLength` 位（即 Message Counter 低段）。接收端为每个 Data ID 维护：

- `lastAuthFv`：最近一次 MAC 验证通过并提交的完整 FV 高水位缓存；
- `latestSyncFv` / Sync 水位 `(tripWM, resetWM)`：最新被接受的 Sync Message 完整 FV 与单调门水位。

收到一帧后，`buildFvCandidates` 以 **MAC 认证缓存优先、Sync 锚点次之** 的顺序，对每个锚点 `A`、令 `N=fvTx`、`block=2^N`、`tfv=提取的截断值`，生成去重候选：

1. **直接拼接（当前 Reset/Trip 周期）**：`direct = (A & ~(block-1)) | tfv`，保留锚点的 Trip/Reset/Message 高位，替换为收到的低 N 位；
2. **Message 低位回绕进位**：`carry = direct + block`。低 N 位从 `2^N-1` 回绕到 0 时，整数加法自然把进位传播穿过 Message 高位、Reset、Trip 的段边界（测试分别覆盖 N=12 在 48 位 Message 内回绕与 `messageBits=12` 时直接令 Reset +1/Message 归 0）；
3. **MaxDelta 有限向后探测**：`direct - k*block`，`k=1..MaxDelta`，覆盖跨低位块的迟到/乱序帧；下溢候选自动跳过。

候选列表按优先级排列，接收器严格按 `VerifyAttempts` 截断 CMAC 调用次数。正确候选由 MAC 密码学绑定唯一确认；伪造候选即使被枚举也无法通过截断标签比对。

### Sync Message 单调门

`ingestSync(dataId, fullFv)` 解码 `(Trip, Reset, Message)` 后执行：

- 首次 Sync：接受并建立水位；
- `Trip < tripWM` → `StaleTrip`，拒绝且不移动任何状态；
- `Trip == tripWM && Reset < resetWM` → `StaleReset`，拒绝；
- `Trip > tripWM` → 接受（新行程使 Reset 域重新开始，允许其 Reset 值低于旧水位）；
- 同 Trip 且 Reset 不回退 → 接受并更新 Sync 锚点。

被拒绝的 Sync 不修改 `latestSyncFv` 与水位，后续合法 Sync 仍可正常建立同步。

## MAC 输入拼接、零填充与截断比对

每次候选核验都构造 AUTOSAR `DataToAuthenticator` 位串：

```
SecOCDataId(16 bit) || AuthenticPayload(payloadBits) || FullFreshnessValue(64 bit)
```

三段按配置的 `BitOrder` 写入位流；逻辑总位长若不是 8 的倍数，缓冲区按零初始化，尾部剩余位即**位对齐零填充**（填充比特为 0），随后把 `ceil(totalBits/8)` 字节交给注入回调。`BitOrder=BigEndian` 且各段字节对齐时，该消息就是教科书式的 `DataID 大端 2 字节 || 载荷 || FV 大端 8 字节`。

回调签名（`secoc::CmacCallbackFn`）：

```cpp
bool (*)(const uint8_t* key, size_t keyLen,
         const uint8_t* message, size_t messageLen,
         uint8_t* macOut, size_t macOutLen, void* userContext);
```

库把配置的 key 拷贝进接收器，每次候选调用回调并请求 `CmacFullLength` 字节（AES-128-CMAC 为 16）。期望截断标签取完整 MAC 的**最高 `AuthInfoTxLength` 位**（MSB-first 装配为整数），与从帧字段按配置比特序解出的截断 MAC 做常量时间整数比对。比对只涉及被传输的高位，MAC 未发送的低位不参与。

仓库附带 `secoc::aes::aesCmac128Callback`（`#include "secoc/aes_cmac.hpp"`，header-only），其 AES-128 与 CMAC 实现通过 FIPS-197 AES 向量及 RFC 4493 的 0/16/40/64 字节 CMAC 向量；测试中发送端与接收端均可用它完成真实密码学端到端验证。

## 认证状态机与安全不变量

`SecOcReceiver::verifyFrame` 返回 `VerifyResult{status, candidatesTried, candidateBudget, acceptedFv, lateCandidate, reason}`，状态包括：

- `Accepted`：截断 MAC 匹配且通过新鲜度门，已提交缓存；`lateCandidate=true` 表示命中高水位之下的向后候选（合法迟到帧，认证通过但高水位缓存不回退）；
- `ReplayRejected`：MAC 合法但候选 FV 等于已提交高水位（精确重放）；
- `MacVerificationFailed`：预算内所有候选均未匹配；
- `UnknownDataId / FrameTooShort / FrameTooLong / LayoutInvalid / MissingCmacCallback / CmacCallbackFailed`：配置、帧边界或回调错误。

严格不变量：

1. **只有截断 MAC 比对通过才会写 `lastAuthFv`/计数**；候选探测全程使用局部向量与局部 MAC 缓冲，不修改运行时状态，因此 MAC 失败/预算耗尽天然等价于“回滚本地计数器”；
2. **每帧 CMAC 调用数 `candidatesTried <= VerifyAttempts`**（测试用计数回调断言）；
3. 伪造高 FV 帧（错误密钥或随机标签）即使触发满预算探测，也不会改变缓存、水位或 Sync 状态，随后合法帧可立即恢复（防止“伪造高计数值导致永久失步”）；
4. Sync 拒绝路径零状态变更；
5. 所有帧/字段访问均边界检查，帧长 > 64 字节直接拒绝，配置布局超 512 位在加载/注册时拒绝。

## 集成用法示例

```cpp
#include "secoc/receiver.hpp"
#include "secoc/config.hpp"
#include "secoc/aes_cmac.hpp"   // 可选：内置 AES-128-CMAC

secoc::SecOcConfig config;
std::string error;
if (!config.loadFile("config/secoc_example.conf", error)) { /* 处理配置错误 */ }

secoc::SecOcReceiver receiver(config);
const uint8_t key[16] = { /* 16 字节 SecOC 密钥 */ };
receiver.setCmacCallback(secoc::aes::aesCmac128Callback, nullptr, key, sizeof(key));

// Sync Message 经宿主自身认证后，把完整 64 位 FV 喂入库做单调校验
auto sync = receiver.ingestSync(0x0100, fullSyncFv);
if (sync.verdict != secoc::SyncVerdict::Accepted) { /* 丢弃滞后 Sync */ }

// CAN-FD 接收路径：frame 指向原始帧，frameLen <= 64
secoc::VerifyResult result = receiver.verifyFrame(0x0100, frame.data(), frame.size());
switch (result.status) {
  case secoc::VerifyStatus::Accepted:          /* 交付 AuthenticPayload 给上层 */ break;
  case secoc::VerifyStatus::ReplayRejected:   /* 重放，丢弃 */ break;
  default:                                     /* 认证失败/格式错误，按 SecOC 策略计数/上报 */ break;
}
```

若宿主已有 HSM/硬件 CMAC 或其他 AES-CMAC 实现，只需实现 `CmacCallbackFn` 注入即可，核心库不链接任何密码学代码。

## 单元测试

`tests/secoc_test.cpp` 自带迷你断言框架，直接 `./build-make/secoc_tests` 或 `ctest` 运行；共 23 个测试组、561 项检查，覆盖：

- 大/小端比特序手工向量、跨字节字段、越界拒绝、多长度/偏移往返；
- 手算非对齐线帧字节（含零填充）、小端奇位长布局；
- 配置解析（十六进制、别名、行内注释、各类非法配置）与示例文件加载；
- AES FIPS-197 与 RFC 4493 CMAC 四个已知向量；
- 截断 MAC 最高位语义与位翻转拒绝；
- 真实 AES-CMAC 大/小端端到端、MAC/FV 位篡改；
- 12 位回绕进位、跨 Reset 段进位、`VerifyAttempts=1` 硬上限；
- 伪造高 FV（错误密钥）不污染缓存且后续恢复；
- 陈旧 Reset/Trip Sync 拒绝与新行程跃迁接受；
- MaxDelta 向后探测命中/预算/窗口边界；
- 重放高水位门与关闭策略；
- 64 字节满布局、65 字节拒绝、无回调/回调失败契约。

## 范围与边界

本库实现题述的 SecOC 接收核验机制、位级编解码、FV 重构与状态机，并提供参考发送器与真实 CMAC 适配用于测试/仿真。它不包含：密钥管理与密钥存储、Sync Message 自身的 MAC 验签（`ingestSync` 假设宿主已完成 Sync PDU 认证）、NvM 计数器持久化、完整 AUTOSAR FVM 主从同步协议与总线/DLC 适配。集成到车规软件时，应在其外层补齐密钥生命周期、Sync PDU 认证、失败计数与故障上报（如 `SEC_OCE_RE_*`）、以及符合目标 ASIL 流程的测试与评审。
