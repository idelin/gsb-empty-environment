# NTAG 424 DNA SDM/SUN 后端核验状态机

纯 C++17 标准库实现的 NTAG 424 DNA Secure Dynamic Messaging / SUN 核验组件，可嵌入射频鉴权网关或后端认证服务。实现不依赖 OpenSSL、Boost 或第三方加密库，自带 AES-128、AES-CMAC、Hex、常量时间比较和线程安全的每标签状态机。

## 实现能力

- AES-128 块加解密与 RFC 4493 AES-CMAC。
- 按 AN12196 建模 `PICCData` 解封：`PICCDataTag || UID(7) || SDMReadCtr(3, LSB first) || RandomPadding(5)`。
- 建模两级密钥体系：
  - `SDMMetaReadKey`：直接解密 16 字节加密 PICC 数据。
  - `SDMFileReadKey`：通过 SV1/SV2 分散派生 SDM ENC/MAC 会话密钥。
- 按 NXP SDM 的截断方式生成/校验 8 字节标签：取 16 字节 CMAC 中第 2、4、…、16 字节（零基下标 `1,3,...,15`），并使用常量时间比较。
- 维护每 UID 计数器高水位，拦截回退、重复提交、超过 24 位计数器上限或服务端接受配额耗尽。
- 连续密码学失败达到阈值后进入定时冻结；冻结期内直接拒绝，冷却结束后重置失败计数。
- 提供内存密钥提供者、CMAC 主密钥分散提供者、线程安全服务、URL 参数解析和可注入时钟。
- 附带 CTest 单元测试、Sanitizer 验证和网关模拟示例。

## 协议映射

标准加密 PICC 示例向量已用于测试：

```text
PICCENCData = EF963FF7828658A599F3041510671E88
SDMMetaReadKey = 00000000000000000000000000000000
解密 PICCData = C704DE5F1EACC0403D0000DA5CF60941
UID = 04DE5F1EACC040
SDMReadCtr 原始字节 = 3D0000（小端数值 61）
```

SDM 会话变量为固定 16 字节：

```text
SV1(ENC) = C3 3C 00 01 00 80 || UID(7) || SDMReadCtr(3)
SV2(MAC) = 3C C3 00 01 00 80 || UID(7) || SDMReadCtr(3)
KSesSDMFileReadENC = AES-CMAC(SDMFileReadKey, SV1)
KSesSDMFileReadMAC = AES-CMAC(SDMFileReadKey, SV2)
```

官方向量测试覆盖：

```text
AES-CMAC(00...00, 3CC30001008004DE5F1EACC0403D0000)
  = 3FB5F6E3A807A03D5E3570ACE393776F

Full CMAC = E194C7EE12D9F7EE8A65C8331B704386
NXP truncated tag = 94EED9EE65337086
```

`macInput` 必须是标签配置中由 `SDMMACInputOffset` 到 `SDMMACOffset - 1` 覆盖的精确 NDEF 文件字节范围。网关不应自行猜测 URL 字符串；若只能取得完整 URL，可使用 `parseEncryptedSdmUrl` 提取 `e`/`picc_data` 与 `c`/`cmac`，并按个人化偏移重建签名输入。

## 状态判定顺序

1. 校验 UID、PICC 密文和截断标签长度。
2. 检查该 UID 是否处于防暴力冻结窗口。
3. 用 `SDMMetaReadKey` 解封 PICCData，并比对解密出的 UID 与射频网关从 ISO/IEC 14443 激活过程获得的 UID。
4. 用 `SDMFileReadKey`、UID 和原始 3 字节计数器派生 MAC 会话密钥。
5. 计算截断 CMAC，并以常量时间比较提交标签。
6. 密码学通过后再执行计数器策略：
   - `incoming > counterLimit`：`CounterExhausted`。
   - 小于已接受高水位：`CounterRollback`。
   - 等于已接受计数器：`DuplicateSubmission`。
   - 达到 `maxAcceptedTaps`：`CounterExhausted`。
   - 严格大于高水位：接受并提交新状态。
7. 密码学、解封、UID 或计数器拒绝均计入连续失败；成功验证清零失败计数并解除冻结。

默认策略为连续 5 次失败冻结 300 秒，24 位计数器上限为 `0xFFFFFF`。这些值均可通过 `AuthPolicy` 调整。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/ntag424_gateway_demo
```

如本机 `git`/编译器默认指向未激活的 Xcode，可显式指定：

```bash
cmake -S . -B build \
  -DCMAKE_CXX_COMPILER=/Library/Developer/CommandLineTools/usr/bin/clang++
```

ASan/UBSan 手动验证：

```bash
clang++ -std=c++17 -Iinclude -g -O1 \
  -fsanitize=address,undefined -fno-omit-frame-pointer \
  tests/test_ntag424.cpp src/aes128.cpp src/cmac.cpp \
  src/sdm.cpp src/state_machine.cpp -o "$TMPDIR/ntag424_tests_san"
```

## 嵌入示例

```cpp
#include "ntag424/state_machine.hpp"

using namespace ntag424;

auto keys = std::make_shared<InMemoryTagKeyProvider>();
keys->registerHexKeys(
    "04DE5F1EACC040",
    "00000000000000000000000000000000", // SDMMetaReadKey
    "00000000000000000000000000000000"); // SDMFileReadKey

AuthPolicy policy;
policy.maxConsecutiveFailures = 5;
policy.freezeDuration = std::chrono::seconds(300);

Ntag424AuthService service(keys, policy);

SdmTapSubmission tap;
tap.uid = hexDecode("04DE5F1EACC040");
tap.piccCiphertext = hexDecode("EF963FF7828658A599F3041510671E88");
tap.providedTag = hexDecode("94EED9EE65337086");
tap.macInput = gatewaySignedNdefRange; // 必须与标签 CMAC 输入范围一致

VerificationResult result = service.verify(tap);
if (result.accepted) {
    // result.counter 为小端解码后的单调计数器
}
```

生产环境应实现 `ITagKeyProvider`，从 KMS、HSM 或密钥管理数据库按 UID 获取两把 16 字节密钥，而不是使用进程内 Map。多副本后端可在每次 `verify` 后持久化 `VerificationResult.state`，并通过 `TagAuthStateMachine::restore` 恢复计数器和冻结状态；高并发部署应使用数据库条件更新或每 UID 串行化，避免两个网关实例同时接受同一计数器。

## 代码结构

- `include/ntag424/bytes.hpp`：字节容器、Hex 和常量时间比较。
- `include/ntag424/aes128.hpp`、`src/aes128.cpp`：AES-128。
- `include/ntag424/cmac.hpp`、`src/cmac.cpp`：AES-CMAC 与 NXP 截断。
- `include/ntag424/sdm.hpp`、`src/sdm.cpp`：PICCData、SV 派生、SDM 标签和 URL 解析。
- `include/ntag424/state_machine.hpp`、`src/state_machine.cpp`：状态机、策略、密钥提供者和网关服务。
- `tests/test_ntag424.cpp`：RFC/AN 向量与状态机回归测试。
- `examples/gateway_demo.cpp`：网关调用序列演示。

## 安全说明

该组件验证的是后端可见的 SDM/SUN 密码学证据和服务端计数器状态。真实部署还必须保护密钥存储、TLS 传输、网关到后端的鉴权、请求幂等、日志中的敏感材料以及时钟同步。NTAG 424 DNA 的 Random ID、LRP、 originality signature、访问权限和标签个性化需在卡片配置阶段正确启用；本库聚焦 SDM 后端核验状态机，不实现完整 ISO/IEC 7816-4 卡片命令栈。
