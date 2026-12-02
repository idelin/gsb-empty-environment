# spdmv — 纯 C++17 SPDM v1.2 核验库

面向硬件信任根验证宿主（加速卡 / 智能网卡等）的可嵌入 C++17 库，实现
DMTF SPDM（DSP0274 v1.2）报文解析、能力/算法策略校验、跨消息转录哈希
（VCA、M1/M2、L1/L2、TH1/TH2）以及严格的协议阶段机与重放防护。

零第三方依赖：仅使用 C++17 标准库；内置 FIPS 180-4 SHA-256/SHA-384 与
HMAC，同时转录引擎通过调用方注入的增量哈希回调（`HashApi`）工作，
生产环境可替换为 mbedTLS / OpenSSL / 硬件加速器。签名与 MAC 校验同样通过
回调注入，库本身只负责精确还原被签名字节与转录摘要。

## 构建与测试

```bash
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/examples/spdmv_demo        # 完整合法握手 + 三类拒绝演示
```

CMake 选项：

- `SPDMV_BUILD_TESTS=ON`（默认）：构建 `spdmv_tests` 并注册 CTest。
- `SPDMV_BUILD_EXAMPLES=ON`（默认）：构建 `spdmv_demo`。

库目标为静态库 `spdmv`，公共头文件位于 `include/spdmv/`，消费者只需：

```cpp
#include "spdmv/spdmv.hpp"
// target_link_libraries(app PRIVATE spdmv)
```

> 无头 macOS 沙箱中 `/usr/bin/ar`、`/usr/bin/ranlib` 可能是依赖 Xcode
> 选择的 xcode-select 垫片而失败；根 CMake 会在检测到
> `/Library/Developer/CommandLineTools/usr/bin/ar` 时自动选用 CLT 归档器，
> Linux/其他平台不受影响。

## 目录结构

```
include/spdmv/
  error.hpp        Status / Error 码
  endian.hpp       小端读写、位掩码、常量时间比较、字节拼接
  constants.hpp    报文码、版本、能力位、算法位掩码、线格式偏移与尺寸
  hash.hpp         注入式增量哈希回调接口 HashApi / IncrementalHash / HMAC
  sha2.hpp         内置 SHA-256/SHA-384 上下文与 HashApi 适配器
  messages.hpp     各报文结构、解析器与构造器
  capabilities.hpp DSP0274 v1.2 能力依赖矩阵
  algorithms.hpp   算法位掩码“恰好单比特 + 交集”校验
  transcript.hpp   多流转录引擎与 64 字节 TH 上下文帧
  verifier.hpp     SpdmVerifier 阶段机门面
  spdmv.hpp         umbrella 头
src/               对应实现（endian/sha2/messages/capabilities/algorithms/
                   transcript/verifier）
tests/             自研轻量测试框架 + 65 个用例（无第三方框架）
examples/           spdmv_demo 端到端演示
```

## 协议校验要点

**通用头（4 字节，小端）**：`SPDMVersion / RequestResponseCode / Param1 /
Param2` 由 `readHeader` 解析；各报文规定为保留的 `Param1/Param2`、
CAPABILITIES 保留字节/保留 u16、ALGORITHMS 保留 u16 等全部强制归零，
违例返回 `ReservedBitsSet`。

**版本协商**：解析 `VERSION` 的 `VersionNumberEntryCount` 与版本字节数组；
`selectCommonVersion` 在宿主支持列表与响应列表交集中选择最高版本
（测试中为 `0x12`），交集为空返回 `VersionNotIntersection`。
GET_VERSION/VERSION 头版本按规范使用基础头版本 `0x10`，后续报文使用协商版本。

**算法选择**：`BaseAsymAlgo`、`BaseHashAlgo`（u32 小端）以及算法表中的
`DHE`/`AEAD`/`KeySchedule` 掩码必须：

- 非零（拒绝零选择，`AlgoZeroSelection`）；
- 恰好一个比特置位（拒绝多比特，`AlgoMultiBit`）；
- 命中 DSP0274 v1.2 已知算法位且位于请求方 offer 交集内
  （`AlgoUnsupported`）。

算法表解析同时兼容经典 v1.2 条目 `{type, count=1, uint16 mask}` 与
广义打包条目 `{type, countByte(高 nibble=固定掩码字节数, 低 nibble=外部算法数),
mask...}`。

**能力矩阵（DSP0274 v1.2 Flags，32 位小端，稀疏位图）**：

| 标志 | 位 | 关键前置/互斥 |
| --- | --- | --- |
| `CERT_CAP` | 1 | 与 `PUB_KEY_ID_CAP` 互斥；`CHAL`/`MUT_AUTH`/测量签名身份锚点 |
| `CHAL_CAP` | 2 | ⇒ `CERT_CAP` 或 `PUB_KEY_ID_CAP` |
| `MEAS_CAP` | 3 | `MEAS_FRESH_CAP`(bit4) ⇒ `MEAS_CAP` |
| `ENCRYPT_CAP` / `MAC_CAP` | 6 / 7 | 会话保护能力 |
| `MUT_AUTH_CAP` | 8 | ⇒ `CERT_CAP` 或 `PUB_KEY_ID_CAP` |
| `KEY_EX_CAP` | 9 | ⇒ `ENCRYPT_CAP` 或 `MAC_CAP`（阻断“声明 KEY_EX 却无加密/完整性”降级） |
| `PSK_CAP` 字段 | 10–11 | ⇒ `ENCRYPT_CAP` 或 `MAC_CAP` |
| `HEARTBEAT_CAP` / `KEY_UPDATE_CAP` | 13 / 14 | ⇒ `KEY_EX_CAP` 或 `PSK_CAP` |
| `HANDSHAKE_IN_THE_CLEAR_CAP` | 15 | ⇒ `KEY_EX_CAP` |
| `PUB_KEY_ID_CAP` | 16 | 与 `CERT_CAP` 互斥 |

保留位（含 bit0、bit5 空洞与 v1.2 未定义高位）置位一律拒绝。

**设备测量**：`MEASUREMENTS`（0x60）固定前缀 8 字节
（头 4 + `NumberOfBlocks` + 24 位 `MeasurementRecordLength`）。解析器按
协商的 BaseAsym 签名长度**精确剥离末尾签名域**，随后逐条遍历 DMTF 测量块
公共头（`MeasurementSpecification=0x01`、`MeasurementIndex`、24 位
`DMTFSpecMeasurementValueSize`），任何 `valueStart + valueSize` 越出记录
返回 `MeasurementBlockOverflow`；块数与 `NumberOfBlocks`、块链消费长度与
`MeasurementRecordLength` 不一致返回 `MeasurementRecordMismatch`。

## 转录哈希

`Transcript` 维护 7 条边界保持的消息流，每次 `append` 保留原始报文分片，
计算摘要时通过注入的 `HashApi` 对每个分片依次 `update`（真正的增量回调）：

- `Vca`：`GET_VERSION/VERSION`、`GET_CAPABILITIES/CAPABILITIES`、
  `NEGOTIATE_ALGORITHMS/ALGORITHMS` 六个**原始字节**按序拼接。
- `L1`：VCA 前缀 + `GET_MEASUREMENTS` 请求 + 剥离签名域的 `MEASUREMENTS`
  响应——即测量签名覆盖的转录。
- `L2`：校验通过的 DMTF 测量块记录（块头+测量值，不含签名）摘要，
  作为 `KEY_EXCHANGE` 中的 `MeasurementSummaryHash`，会话会交叉比对
  响应回显值。
- `M1`：VCA + `CHALLENGE` + 剥离签名的 `CHALLENGE_AUTH`（挑战签名转录）；
  `M2`：挑战阶段段。
- `Th1`：VCA + 测量交换 + `KEY_EXCHANGE` 请求 + 剥离签名的
  `KEY_EXCHANGE_RSP`。
- `Th2`：Th1 序列 + `FINISH` 请求 + 剥离 HMAC 的 `FINISH_RSP`。

TH1/TH2 在哈希输入前插入**固定 64 字节上下文前缀帧**
（`makeThContextPrefix`）：

```
[0..3]  "SPDM" 魔数
[4]     上下文帧版本 = 1
[5]     协商 SPDM 版本（0x12）
[6]     阶段标签（1=TH1，2=TH2）
[7]     哈希算法 id（0=SHA-256，1=SHA-384）
[8..63] ASCII 标签（≤56 字节），剩余字节以 0x00 确定性填充
```

该帧把协议版本、阶段与哈希算法绑定进 TH 摘要，防止跨阶段/跨算法混淆；
其字节布局与 TH1/TH2 摘要均有 Node crypto 独立生成的已知答案向量测试
（`tests/test_transcript.cpp`），内置 SHA-256/384 亦通过 NIST 向量与
RFC 4231 HMAC 向量。

## 阶段机与重放防护

`SpdmVerifier` 以严格相位推进：

```
Idle → AwaitingVersion → VersionReceived → AwaitingCapabilities →
CapabilitiesReceived → AwaitingAlgorithms → AlgorithmsReceived →
AwaitingMeasurements → MeasurementsReceived → AwaitingKeyExchange →
KeyExchangeRspReceived → AwaitingFinish → Established
```

- 每个响应仅在对应等待相位被接受；跳步（如未完成 VCA/KEY_EX 直接投递
  `FINISH_RSP`）返回 `PhaseSkip`。
- 每个响应码成功处理一次后记入已见集合；重复投递旧阶段响应
  （重放 VERSION/MEASUREMENTS/FINISH_RSP 等）返回 `ReplayDetected`。
- 构造器只允许在正确相位生成请求；请求字节在构造时**原样**进入转录，
  保证 `GET_VERSION/GET_CAPABILITIES/NEGOTIATE_ALGORITHMS` 的精确字节
  被纳入后续 L1/TH 转录与签名校验。
- 测量签名、KEY_EXCHANGE_RSP 签名、FINISH_RSP HMAC 分别经注入回调校验；
  失败返回 `SignatureInvalid` / `MacInvalid`，缺少回调返回
  `CallbackMissing`。

## 嵌入集成示例

```cpp
spdmv::VerifierConfig cfg;
cfg.defaultHashAlgo = spdmv::HashAlgo::Sha384;
cfg.hashApi = &my_mbedtls_hash_api;          // 可选；nullptr 用内置 SHA
cfg.signatureVerifier = [](const std::string& scheme,
                           const spdmv::Bytes& digest,
                           const spdmv::Bytes& sig) {
    return my_ecdsa_p384_verify(scheme, digest, sig);  // 真实 BaseAsym 验签
};
cfg.macVerifier = [](const spdmv::Bytes& th2, const spdmv::Bytes& mac) {
    return my_finish_hmac_check(th2, mac);
};
spdmv::SpdmVerifier verifier(cfg);

spdmv::Bytes req;
verifier.buildGetVersion(req);
transport_send(req);
// ... 收到响应后：
if (!verifier.handleResponse(rsp).ok()) { /* 记录错误码并中止 */ }
```

## 测试覆盖（65 个用例 / 375+ 断言）

- `test_sha`：SHA-256/384 NIST 向量、增量分片等价、HMAC RFC4231/已知向量、
  注入回调计数。
- `test_messages`：小端编解码、4 字节头与截断、VERSION/CAP/ALG/MEAS/KEX/FINISH
  往返与保留位。
- `test_capabilities`：完整合法组合；KEY_EX/PSK 缺 ENC/MAC、HITC 缺 KEY_EX、
  CERT 与 PUB_KEY_ID 互斥、CHAL/MUT_AUTH 缺身份锚、会话服务缺会话、
  MEAS_FRESH 缺 MEAS、保留位等全部阻断。
- `test_algorithms`：多比特/零选择/越出交集/未知比特拦截，保留字段与截断，
  打包表编码兼容。
- `test_measurement`：块链正常遍历、`DMTFSpecMeasurementValueSize` 越界、
  块头截断、非法规格、块数/记录长度不一致、签名域精确剥离与篡改。
- `test_transcript`：原始拼接已知答案、64 字节 TH 帧布局与 TH1/TH2 独立向量、
  标签长度限制、注入回调逐分片驱动、流隔离与顺序敏感性。
- `test_challenge`：CHALLENGE_AUTH 解析与 M1/M2 转录验签及篡改。
- `test_handshake`：SHA-256/P-256 与 SHA-384/P-384 两条完整合法握手
  （测量验签、TH1 签名、TH2 HMAC、双端转录一致）；测量块/签名篡改、
  KEX 摘要不一致、KEX 签名篡改、FINISH MAC 篡改、长度越界、缺验签回调、
  调用方注入 HashApi 全流程。
- `test_state_machine`：跳步拒绝、乱序码拒绝、VERSION 重复与全流程后旧响应
  重放、构造器相位约束、相位递进、非法能力掩码阻断 VCA。

测试同时在 `-fsanitize=address,undefined` 下运行通过。

## 安全边界说明

本库是**核验侧**协议逻辑库：报文解析、策略校验、转录拼装与状态机完整；
非对称签名/ AEAD / 密钥协商等密码运算通过回调由宿主密码栈提供（仓库内置
SHA-2/HMAC 仅用于转录与测试替身）。生产集成时应注入真实的
BaseAsym 验签（ECDSA/RSA-PSS 等）与会话 MAC 校验，并将证书链/公钥锚点
校验放在 `SignatureVerifier` 实现内。
