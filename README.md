# BPSec C++17 安全块引擎（RFC 9171 / 9172 / 9173）

面向深空与弱连通 DTN 路由器宿主的可嵌入 BPSec（Bundle Protocol Security）引擎。
纯 C++17 标准库实现，**不链接任何第三方库**：自带确定性严格 CBOR 编解码、
SHA-256 / HMAC-SHA-256 与 AES-128-GCM，并实现 BPv7 束与 BIB（块类型 11）/
BCB（块类型 12）中 ASB（Abstract Security Block）的解析、策略校验、
BCB 先解密认证、BIB 后验签的完整流水线。

## 能力总览

- **BPv7 解析/编码**：CBOR 数组编码的 Primary Block（版本 7、处理标志、CRC 类型、
  目的/源/报告 EID、创建时间戳、生命周期、可选分片字段）、Payload Block（类型 1，
  块号恒为 1）与任意扩展块；束是“主块数组 + 各规范块数组”的拼接序列。
- **EID**：支持 `ipn:<node>.<service>`（CBOR `[2,[n,s]]`，与 RFC 9173 示例
  `ipn:2.1 → 8202820201` 逐字节一致）与 `dtn:` 文本 SSP（含 `dtn:none`）。
- **ASB 抽取**：目标块号列表、Security Context ID（BIB-HMAC-SHA2=1、
  BCB-AES-GCM=2）、Security Flags、Security Source EID、上下文参数数组与
  **按目标分组的安全结果数组**（RFC 9172：`security-results = [ [result,...], ... ]`，
  每个目标一组，顺序与目标列表一致）。
- **RFC 9173 默认上下文常量**：
  - BIB 参数：`1=SHA Variant`（`5=HMAC 256/256`，即本引擎使用的 HMAC-SHA-256；
    默认 6=SHA-384 不实现）、`2=Wrapped Key`、`3=Integrity Scope Flags`（默认 7）。
  - BCB 参数：`1=IV`（12 字节）、`2=AES Variant`（`1=A128GCM`）、
    `3=Wrapped Key`、`4=AAD Scope Flags`（默认 7）；结果 `1=128 位 GCM Tag`。
  - Scope 位（IANA 注册表）：`0x01` 主块、`0x02` 目标块首部三元组
    （类型码/块号/控制标志的规范 CBOR 整数拼接）、`0x04` 安全块自身首部三元组；
    目标块 BTSD（载荷原始字节）始终纳入 IPPT。
- **严格确定性 CBOR**：最短整数编码校验（拒绝 `18 01`、`19 0001` 等非规范整数）、
  拒绝不定长数组/字符串、tag、map、浮点与尾随字节；编码器始终输出规范最短形式与
  定长数组，字段顺序固定，无随机/时间依赖（IV 与密钥由宿主注入）。
- **处理次序强制**：`verify` 先解析全部外层 ASB → 逐 BCB 做 AES-128-GCM
  解密+Tag 认证（成功后就地还原目标数据，并可解析被 BCB 包裹的内层 BIB ASB）→
  策略/绑定/重复目标/源一致性检查 → 最后才逐 BIB 计算 HMAC 并常量时间比较。
  任一 BCB 认证失败立即返回，**不会进入 BIB 验签阶段**；报告 `trace` 记录真实次序。
- **威胁拦截**（均有单元测试与 demo 矩阵覆盖）：

  | 攻击 / 异常 | 检测点 | 错误码 |
  |---|---|---|
  | 同一目标被多个同类安全块重复指向（含单 ASB 内重复） | 同类型 `(secType,target)` 归属表 | `DuplicateSecurityTarget` |
  | 策略要求的 BIB/BCB 被中继剥离 | 策略绑定 + 块类型存在性 | `MissingRequiredSecurityBlock` |
  | 目标块号替换（改 ASB 目标列表 / 改块头块号） | 策略绑定比对、目标存在性、密码学验签 | `TargetSubstitution` / `TargetBlockNotFound` / `BibVerifyFailed` |
  | 非规范 CBOR 整数编码 | 严格解码器 | `NonCanonicalInteger` |
  | 跨 EID 源伪造（ASB 源 ≠ 主块源 / 非允许源） | 源绑定校验（HMAC 不覆盖 ASB 源字段，必须策略层核对） | `SecuritySourceMismatch` |
  | 密文/AAD/Tag 篡改、错误密钥 | AES-GCM 认证 | `BcbAuthenticationFailed` |
  | 主块/目标头/载荷篡改、HMAC 密钥错误 | HMAC-SHA-256 常量时间校验 | `BibVerifyFailed` |
  | 安全块自指向、未知上下文/算法、缺密钥/参数 | 结构与策略校验 | `SecurityBlockSelfTarget` / `UnsupportedContext` / `UnsupportedAlgorithm` / `KeyNotFound` / `BadParameter` |

- **嵌套场景验证**：`BIB(块2)→载荷(块1)` 签名明文后 `BCB(块3)→载荷(块1)`
  加密，线上为 `主块 + 密文载荷 + 明文 BIB ASB + BCB ASB`，验证时 BCB 先解密载荷、
  BIB 再验签；另有 `BCB→BIB 块` 的深嵌套（BIB ASB 被加密，BCB 解密后才可解析）。

## 目录结构

```
include/bpsec/
  bytes.h       Bytes/ByteView、hex、常量时间比较、大端读写
  cbor.h        CborValue、严格 CborReader、规范 cborEncode
  sha256.h      Sha256 与 hmacSha256
  aes_gcm.h     AES-128 块密码与 AES-128-GCM 加解密
  eid.h         BPv7 EID（ipn/dtn）解析与规范编码
  bundle.h      PrimaryBlock/Block/Bundle、parseBundle/encodeBundle
  asb.h         Asb/SecurityParameter/SecurityResult 与 RFC 常量、parseAsb
  policy.h      SecurityPolicy/RequiredBinding、KeyProvider/StaticKeyProvider
  engine.h      BpsecEngine、VerifyReport/BpsecIssue/错误码、protectNested
src/            上述模块的实现（libbpsec 静态库）
tests/          零依赖微型测试框架 + 29 个用例（CBOR/密码学/EID-Bundle-ASB/引擎）
examples/demo.cpp  端到端快乐路径 + 7 项攻击矩阵（同时注册为 CTest）
scripts/build_and_test.sh  一键配置/构建/测试（自动探测捆绑工具链）
```

## 构建与测试

要求 CMake ≥ 3.16 与支持 C++17 的编译器（Apple Clang / GCC / Clang）。
本仓库在 macOS + Apple Clang 21（Command Line Tools）下验证；沙箱中 `/usr/bin/ar`
等 Xcode 桩不可用时，`CMakeLists.txt` 会自动选用
`/Library/Developer/CommandLineTools/usr/bin/ar|ranlib`。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
```

或直接：

```bash
./scripts/build_and_test.sh
```

产物：`build/libbpsec.a`（可嵌入静态库）、`build/bpsec_tests`（单元测试）、
`build/bpsec_demo`（演示/攻击矩阵，退出码 0 表示全部通过）。

直接运行：

```bash
./build/bpsec_tests        # 29 个用例 / 158 项检查
./build/bpsec_demo         # 嵌套加解密验签 + 攻击矩阵
```

## 嵌入使用

```cpp
#include "bpsec/engine.h"
#include "bpsec/policy.h"

using namespace bpsec;

auto keys = std::make_shared<StaticKeyProvider>();
EID source = EID::ipn(2, 1);
keys->putKey(kCtxBibHmacSha256, source, hmacKey32);  // 32B HMAC 密钥
keys->putKey(kCtxBcbAesGcm,  source, aesKey16);     // 16B AES-128 密钥

SecurityPolicy policy;
policy.requireBib(source, {1});   // 策略：块 1 必须被 BIB(上下文1) 保护
policy.requireBcb(source, {1});   // 策略：块 1 必须被 BCB(上下文2) 加密

BpsecEngine engine(keys, policy);

// 发送侧：一次性构造 主块 + 载荷(块1) + BIB(块2) + BCB(块3)
PrimaryBlock pb = makePrimary();                 // 源/目的/时间戳/生命周期
ProtectOptions opt;
opt.bcbIv = iv12;                                // 宿主保证 IV+密钥唯一
ProtectOutcome out = engine.protectNested(pb, payload, source,
                                          hmacKey32, aesKey16, opt);
// out.bundle 即线上 CBOR 束；out.ok 为真

// 路由器接收侧：严格流水线校验
VerifyReport report = engine.verify(ByteView(out.bundle));
if (!report.ok) {
    // report.issues[0].code / .message 给出精确拦截原因
    // 例如 DuplicateSecurityTarget / MissingRequiredSecurityBlock /
    //      TargetSubstitution / NonCanonicalInteger / SecuritySourceMismatch /
    //      BcbAuthenticationFailed / BibVerifyFailed
}
for (const std::string& step : report.trace) { /* 审计日志：BCB→BIB 顺序 */ }
```

也可使用细粒度 API 自行拼装：`parseBundle` / `encodeBundle`、
`BpsecEngine::addBib` / `addBcb`（在 `Bundle` 上追加安全块并计算结果）、
`parseAsb`、`buildIppt` / `buildBcbAad`。密钥来源可实现 `KeyProvider`
接入 KMS/HSM/每源密钥表；`StaticKeyProvider` 仅为内存实现。

## 密码学正确性

所有算法均为手写标准实现，并以已知答案向量（KAT）锁定：

- SHA-256：`"" → e3b0c442…2b855`、`"abc" → ba7816bf…20015ad`。
- HMAC-SHA-256：RFC 4231 用例 1
  （key=`0x0b*20`，"Hi There" → `b0344c61…2cff7`），以及与 Node/OpenSSL
  独立计算一致的 ASCII 密钥向量。
- AES-128：FIPS-197 向量
  key=`000102…0f`、pt=`001122…ff` → `69c4e0d86a7b0430d8cdb78070b4c55a`；
  零密钥零明文 → `66e94bd4ef8a2c3b884cfa59ca342b2e`。
- AES-128-GCM：三组与 Node `crypto`（OpenSSL）逐字节一致的 (ct,tag) 向量，
  含带 AAD/非空明文、全零空消息 tag
  `58e2fccefa7e3061367f1d57a4e7455a`，以及 FIPS 密钥单块向量；
  并验证密文/Tag/AAD 单比特篡改均被拒绝。

## 范围与约定

- 仅实现任务要求的 **HMAC-SHA-256（SHA Variant 5）** 与 **AES-128-GCM（Variant 1，
  12 字节 IV、128 位 Tag）**；AES-192/256、SHA-384/512、密钥包装（KW）、
  COSE 上下文不在范围内，遇到会返回 `UnsupportedAlgorithm`。
- 仅处理 `block-crc-type = 0`（无 CRC）的块/主块；RFC 9173 中 CRC 移除流程
  与 CRC 块不在本引擎范围。
- 引擎不生成随机数、不做网络 I/O、不持有线程；IV 唯一性与密钥分发由宿主策略负责
  （RFC 9173 要求 per-invocation IV 与密钥配对唯一）。
- 安全源一致性默认强制 ASB Source == Primary Source；可通过 `SecurityPolicy`
  调整（关闭或配置 `allowedSources`），以适配网关注入等合法拓扑。
