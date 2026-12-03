# nas5g-sec：可嵌入的 C++17 5G NAS 安全核验库

面向 5G 核心网 AMF 控制面信令解析引擎的零外部依赖 C++17 库，依据
**3GPP TS 24.501**（5GS NAS 协议）实现 NAS 安全头核验、32 位 NAS COUNT
重放/溢出防护、NAS 信令完整性校验（128-NIA2 / AES-CMAC）以及安全上下文
建立后的明文与空加密（NEA0）降级防护。

## 规范依据

- TS 24.501 §9.2 NAS 消息结构、§9.3 安全头类型（Table 9.3.1-1）、
  §9.11.3 NAS security algorithms 编码；
- TS 24.501 §4.4.3 NAS COUNT / NAS sequence number、重放保护与
  COUNT wrap around；§4.4.4 NAS 信令完整性保护与 AMF 完整性核验；
- TS 33.501 / TS 33.401：5G NAS 安全上下文、算法标识与 DIRECTION 位
  （0=上行 UE→AMF，1=下行 AMF→UE）；
- TS 35.215：128-NIA2（AES-CMAC）与 128-NEA2（AES-CTR）；
- FIPS-197（AES）与 RFC 4493（AES-CMAC）。

## 防护能力

| 需求 | 实现位置 | 测试覆盖 |
| --- | --- | --- |
| 核验 EPD=0x7E（5GMM），拒绝 0x7F/0x00/0xFF 等 | `include/nas5g/message.hpp`、`src/message.cpp` | `test_message.cpp` |
| 核验安全头类型（低 4 bit，仅 0..4 已定义）与 spare 半字节 | 同上 | 保留值 5..15、spare 非零、全部 SHT 解析 |
| 解析 10 字节安全头：MAC(4, BE) + NAS COUNT(4, BE) + 内嵌消息 | `ParsedNasMessage` | 大端字段、截断报文、密文内嵌 |
| 32 位 NAS COUNT 逐方向追踪：基线、单调推进、重复/陈旧重放拒绝 | `include/nas5g/count_tracker.hpp` | 顺序、重放、乱序、初始基线、gap |
| COUNT 溢出/wrap（0xFFFFFFFF→0）检测，默认拒绝并要求重建上下文 | `NasCountTracker::inspect` | wrap 拒绝、`reset()` 恢复、允许 wrap 策略 |
| 信令完整性：软件实现 AES-128 + AES-CMAC，按 EIA2 构造 `COUNT‖BEARER‖DIRECTION‖PDU`（MAC 字段置零），恒定时间比较 | `src/aes.cpp`、`src/cmac.cpp`、`src/eia2.cpp` | FIPS-197 向量、RFC 4493 三组向量、篡改/错钥/方向绑定 |
| 密文信令（SHT=2/4）完整性覆盖密文；附带 128-NEA2 AES-CTR 加解密 | `src/nea2.cpp`、`src/builder.cpp` | NEA2 往返、COUNT/方向绑定、密文篡改 MAC 失败 |
| 上下文建立后严格拒绝明文 NAS，可按消息类型配置白名单 | `include/nas5g/policy.hpp`、`src/verifier.cpp` | 明文拒绝、白名单放行、初始流程放行 |
| 拒绝空加密 NEA0 / 空完整性 NIA0 与策略外算法；SMC 算法字节降级判定 | `SecurityPolicy`、`checkAlgorithmSelection`、`isAlgorithmDowngrade` | 0x20(IA2/EA0) 拒绝、0x22 放行、显式许可、端到端降级场景 |
| 可构造合法受保护报文的构建器（测试与集成方使用） | `include/nas5g/builder.hpp` | 全部完整性/流水线用例基于真实签名报文 |

核验流水线顺序（`NasSecurityVerifier::verify`）：

1. 结构解析：长度、EPD=0x7E、spare 位、SHT 取值与安全头长度；
2. 明文路径：上下文已建立时按策略/白名单裁决；初始 SMC 算法字节过降级闸门；
3. 保护路径：要求已建立上下文 → 策略校验协商算法（NEA0 默认拒绝）；
4. COUNT 检查（不修改状态）：Initial/Fresh 放行，Duplicate/ReplayOld/
   InitialMismatch/WrapOverflow 拒绝；
5. NIA2 MAC 核验（MAC 字段置零的 PDU 副本 + EIA2 参数前缀）；
6. 仅当 MAC 通过后才 `commit()` COUNT，保证被篡改报文不会消耗计数。

## 目录结构

```
CMakeLists.txt              # 构建配置（静态库 + 测试 + 示例 + install）
include/nas5g/              # 公开 C++17 接口（零外部依赖）
  types.hpp                 # 常量、枚举、错误码、AlgorithmSelection、ByteSpan
  bytes.hpp                 # 大端读写、恒定时间比较、hex
  aes.hpp / cmac.hpp        # FIPS-197 AES-128 与 RFC 4493 AES-CMAC
  eia2.hpp / nea2.hpp       # 3GPP 128-NIA2 MAC 与 128-NEA2 CTR
  count_tracker.hpp         # 32 位 NAS COUNT 重放/溢出追踪
  message.hpp               # TS 24.501 NAS 报文解析
  policy.hpp                # AMF 安全策略与降级判定
  context.hpp               # NAS 安全上下文（密钥/算法/双向 COUNT）
  builder.hpp               # 合法保护报文构造器
  verifier.hpp              # AMF 入口核验门面
  nas5g.hpp                 # 聚合头
src/                        # 对应实现
tests/                      # 自研微型测试框架 + 43 个用例（6 个测试文件）
examples/basic_verify.cpp   # 端到端用法演示（同时注册为 ctest）
```

## 构建与测试

要求 C++17 编译器与 CMake ≥ 3.16，**无任何第三方依赖、无需联网**。

```bash
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

也可直接运行：

```bash
./build/nas5g_tests      # 43 个单元/场景用例，全部通过时退出码 0
./build/nas5g_demo       # 完整性/重放/明文/降级四连演示
```

可选开关：`-DNAS5G_BUILD_TESTS=OFF`、`-DNAS5G_BUILD_EXAMPLES=OFF`。
安装为系统/前缀静态库与头文件：

```bash
cmake --install build --prefix /path/to/install
# 下游：clang++ -std=c++17 -I/path/to/install/include app.cpp \
#       /path/to/install/lib/libnas5g.a -o app
```

> macOS 沙箱中 `/usr/bin/ar` 可能是失效的 xcode-select 垫片；CMake 会在
> 配置阶段探测并选用 `/Library/Developer/CommandLineTools/usr/bin/ar`，
> 也可用 `-DCMAKE_AR=... -DCMAKE_RANLIB=...` 显式指定。

## 快速使用

```cpp
#include "nas5g/nas5g.hpp"

nas5g::SecurityPolicy policy = nas5g::SecurityPolicy::amfStrict(); // 默认最严
nas5g::NasSecurityVerifier verifier(policy);

nas5g::NasSecurityContext context;
context.establish(kNasInt, kNasEnc,
                  nas5g::AlgorithmSelection{
                      nas5g::IntegrityAlgorithm::EIA2_AesCmac,
                      nas5g::CipherAlgorithm::NEA2_AesCtr});
verifier.attachContext(&context);

// pdu 为 AMF 从 NGAP/NAS 承载收到的完整 NAS PDU；上行默认 Direction::Uplink
nas5g::VerificationResult result = verifier.verify(pdu,
                                                   nas5g::Direction::Uplink);
if (!result.accepted) {
    // result.error（NasError）与 result.detail 可直接用于日志/拒绝信令
    // 例如 MacMismatch / ReplayDetected / PlaintextAfterContext /
    //      NullCipheringDenied / CountOverflowWrap
    return rejectAndLog(result);
}
// result.messageType / result.count / result.macVerified 可供引擎继续处理
```

构造合法受保护报文（测试、仿真或对端联调）见 `examples/basic_verify.cpp`
与 `nas5g::buildProtectedNasMessage`。

## 测试与验证向量

- AES-128 通过 FIPS-197 Appendix C.1 已知答案向量；
- AES-CMAC 通过 RFC 4493 空报文/16 字节/40 字节向量（子密钥 L 与
  K1/K2 亦与规范一致）；
- 43 个用例覆盖：EPD/SHT/头解析、COUNT 全部分支、NIA2 签名/篡改/错钥/
  方向绑定、NEA2 往返、明文白名单、NEA0/NIA0 拒绝、SMC 算法降级、
  AMF 完整生命周期与多上下文隔离。

## 范围说明

本库内置软件实现的 128-NIA2（AES-CMAC）与 128-NEA2（AES-CTR），足以完成
TS 24.501 控制面完整性核验与密文路径验证；NIA1/NIA3、NEA1/NEA3
（SNOW 3G / ZUC）的算法标识已被策略识别，其密码原语可通过在核验流水线外
接入对应 MAC/ cipher 提供方扩展。库仅依赖 C++17 标准库，可直接以源码
或静态库形式嵌入 AMF 信令处理引擎。
