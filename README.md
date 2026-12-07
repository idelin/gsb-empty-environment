# bissca — 零依赖 C++17 BISS-CA 内容加密与授权核验库

面向卫星广播接收网关解码宿主的嵌入式库，实现 EBU Tech 3292 风格
BISS-CA 控制面（EMM/ECM）与数据面（MPEG-TS 解扰）所需的全部密码学与
策略核验逻辑。**仅使用 C++17 标准库**（大整数运算使用编译器内建
`__uint128_t`，不链接任何第三方加密库），可直接以静态库 `bissca` 嵌入宿主。

## 能力清单

- **MPEG-TS 分组解析**：严格校验 `0x47` 同步字；解析 13 位 PID、
  TEI/PUSI/优先级、适配域控制位 AFC、4 位连续性计数器与适配域长度；
  正确跳过适配域并定位载荷偏移；识别 2 位加扰控制位 TSC
  （`00` 明文 / `01` 保留故障 / `10` 偶密钥 / `11` 奇密钥）。
- **原生密码学**：
  - SHA-256（FIPS 180-4，流式接口）与 HMAC-SHA-256（RFC 2104）；
  - AES-128（FIPS 197，完整密钥扩展/加解密）+ CBC（PKCS#7，用于 ECM
    控制字信封）与 CBC-CTS(CS3) 长度保持模式（用于 188 字节 TS 载荷，
    任意长度 ≥16 均可原地加解密）；
  - 64 位 limb 大整数 + Knuth 长除法 + 二进制模幂，支撑 **RSA-2048
    OAEP-SHA-256 / MGF1-SHA-256**（RFC 8017）解封 ESW。
- **控制面授权核验**：
  - 接收端 RSA 私钥解封 EMM 中的 16 字节会话字 ESW；
  - 核对接收端标识的 SHA-256 摘要（目标不匹配即拒收）；
  - 按 MSB-first 吊销位图核对接收端索引，命中即拒收并进入 fail-closed
    吊销锁存；
  - 由 ESW 域分离派生 AES/MAC 密钥，AES-CBC 解密 ECM 中的
    `CW_Even/CW_Odd`；
  - ECM HMAC-SHA-256 完整性（恒定时间比较，覆盖信封头与全部字段）；
  - 32 位加密周期号 CP 按 PID **严格单调递增**，重放/过期 CP 拒收；
  - ECM 目标 PID 与路由上下文绑定校验。
- **数据面解扰与攻击拦截**：
  - 按 TSC 逐包切换偶/奇 CW，IV 由 `HMAC(CW, PID|TSC|AFC|CC|len)`
    确定性派生，奇偶切换对宿主透明；
  - 加密强制 PID 上 `TSC=00` 明文降级帧 → `CleartextDowngrade`；
  - `TSC=01` 保留位帧 → `ReservedTsc`；
  - CW 按 PID 命名空间隔离，跨 PID 盗用控制字 → `NoKeyForPid` /
    `CrossPidKey`，ECM 路由错配 → `EcmPidMismatch`；
  - 重放过期 CP 的 ECM → `EcmCpReplay`（控制面状态机拦截）。
- **单元测试**：自研零依赖测试框架 + CTest，29 个用例，覆盖题目要求的
  RSA-OAEP 授权解封、吊销拦截、奇偶密钥无缝切换、明文降级拒收，以及
  NIST/RFC 标准向量和一个由 OpenSSL 独立生成的 RSA-OAEP-SHA256 交叉向量。

## 目录结构

```
include/bissca/
  common.hpp          Bytes/大端编解码/ByteReader-Writer/Rng/错误码/位图
  sha256.hpp           SHA-256
  hmac.hpp             HMAC-SHA-256
  aes128.hpp           AES-128 + CBC(PKCS7) + CBC-CTS
  bigint.hpp           大整数 / 模幂 / RSA 密钥结构
  rsa_oaep.hpp         RSA-2048 OAEP-SHA256 加解密 + MGF1
  ts_packet.hpp        188 字节 MPEG-TS 解析/构造/载荷解扰
  biss_messages.hpp    EMM/ECM 线格式、构造/解析、ESW 密钥派生
  ca_host.hpp          CaHost 宿主门面 + KeyVault 每-PID CW 状态机
src/                   上述头文件的实现
tests/                 bissca_tests（29 个用例）+ 固定 RSA 测试夹具
examples/quickstart.cpp 端到端宿主用法演示（CTest 目标 bissca_quickstart）
tools/gen_test_fixture.js  仅开发期使用：生成测试 RSA 夹具/OpenSSL 交叉向量
```

## 构建与测试

要求 CMake ≥ 3.16 与支持 C++17 的编译器（Apple Clang / Clang / GCC）。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure

# 或直接运行测试二进制
./build/tests/bissca_tests
./build/bissca_quickstart
```

本仓库在 macOS + Apple Clang 21 下以 `-Wall -Wextra -Wpedantic` 零警告通过。
若系统 `/usr/bin/ar` 是失效的 `xcode-select` 垫片，`CMakeLists.txt` 会自动
改用 `/Library/Developer/CommandLineTools/usr/bin/ar|ranlib`；也可在配置时
显式传入 `-DCMAKE_AR=.../ar -DCMAKE_RANLIB=.../ranlib`。

库本身不依赖 Node/OpenSSL；`tools/gen_test_fixture.js` 只在开发时用来生成
`tests/fixtures.hpp` 中的固定测试密钥与交叉向量（已提交，构建无需网络或 Node）。

## 线格式概要（大端）

所有 BISS-CA 消息共享 12 字节信封：

```
u16 magic=0x4243 ('BC') | u8 version=1 | u8 type (1=EMM,2=ECM)
u32 seq | u16 bodyLength | u8 flags | u8 reserved
```

**EMM body**：`u8 receiverDigest[32] = SHA256(接收端ID)` |
`u16 bitmapLen` | `revocationBitmap[bitmapLen]`（MSB-first，位索引=
`ReceiverIdentity::index`）| `u8 oaep[256]` =
`RSA-OAEP-SHA256(接收端公钥, ESW[16])`。

**ECM body（104 字节认证字段 + 32 字节 HMAC）**：

```
u32 cp | u16 targetPid | u8 flags(=1) | u8 reserved
u8 ivEven[16] | u8 cwEvenEnc[32]   # AES-128-CBC/PKCS7(aesKey, ivEven, CW_Even[16])
u8 ivOdd[16]  | u8 cwOddEnc[32]    # AES-128-CBC/PKCS7(aesKey, ivOdd,  CW_Odd[16])
u8 hmac[32]    # HMAC-SHA256(macKey, 整个消息去掉末尾 32 字节)
```

密钥派生（域分离）：`aesKey = HMAC-SHA256(ESW, "BISSCA-ECM-AES128-KEY/v1")[0:16]`，
`macKey = HMAC-SHA256(ESW, "BISSCA-ECM-HMAC256-KEY/v1")`。

**TS 数据面**：载荷区域用 `CW`（16 字节 AES-128 密钥）做 AES-128-CBC-CTS(CS3)
长度保持加解密；每包 IV 为
`HMAC-SHA256(CW, "BISSCA/TS-CTS-IV/v1" || u16 pid || u8 tsc || u8 afc ||
u8 cc || u16 payloadLen)` 的前 16 字节，收发双方由分组头与所选 CW 确定性
复现，无需在线传输 IV。解扰输出包会把 TSC 位清零为 `00` 并回填明文载荷。

## 宿主接入示例

```cpp
#include "bissca/ca_host.hpp"

bissca::ReceiverConfig cfg{ receiverIdentity, rsaPrivateKey }; // 私钥 n/d
bissca::CaHost host(std::move(cfg), /*加密强制 PID*/ {0x0100});

host.processEmm(emmBytes);                          // 解封 ESW + 目标/吊销核验
host.processEcm(ecmBytes, /*expectedPid=*/0x0100); // HMAC/CP/CW 安装

auto out = host.processPacket(tsPacket188); // 按 TSC 自动选偶/奇 CW
// out.payload 为明文载荷；out.packet 为 TSC=00 的 188 字节输出包
```

所有核验失败抛出 `bissca::BissCaError`，其 `code()` 返回稳定的
`bissca::ErrorCode`（如 `CleartextDowngrade`、`ReservedTsc`、
`EcmCpReplay`、`ReceiverRevoked`、`EmmTargetMismatch`、`EcmMacFailed`、
`NoKeyForPid`、`CrossPidKey`、`OaepDecodeFailed`）。网关应捕获并按错误码
告警/丢帧；`ReceiverRevoked` 会使宿主进入 fail-closed 锁存。

## 安全拦截与测试映射

| 攻击/故障 | 拦截点 | 错误码 | 主要测试 |
| --- | --- | --- | --- |
| RSA-OAEP 授权解封 | `CaHost::processEmm` | `OaepDecodeFailed` | `test_crypto` 交叉向量/往返；`test_emm` |
| 接收端目标不匹配 EMM | EMM 摘要恒定时间比对 | `EmmTargetMismatch` | `emm target digest mismatch is rejected` |
| 接收端已吊销 | 吊销位图位检查 + 锁存 | `ReceiverRevoked` | `emm revocation bitmap rejects revoked receiver`；集成用例 |
| ECM 篡改/错误 ESW | HMAC-SHA256 校验 | `EcmMacFailed` | `ecm hmac integrity rejects tampered messages`；`ecm before emm...` |
| 过期/重放 CP | 每-PID CP 严格单调 | `EcmCpReplay` | `ecm cp must be strictly monotonic and replays are rejected` |
| 明文降级帧 | 强制 PID + TSC=00 | `CleartextDowngrade` | `dataplane rejects cleartext downgrade on mandatory pid` |
| 保留 TSC=01 | 数据面 TSC 策略 | `ReservedTsc` | `dataplane rejects reserved tsc=01 frames` |
| 跨 PID 盗用 CW | PID 命名空间 KeyVault + 绑定守卫 | `NoKeyForPid`/`CrossPidKey`/`EcmPidMismatch` | `dataplane blocks cross pid control word theft`；`ecm pid routing...` |
| 奇偶密钥切换 | TSC 选键 + 确定性 IV/CTS | —（正确解扰） | `dataplane seamless even odd key switching across packets` |
| TS 同步/结构损坏 | 解析器边界与同步校验 | `BadSync`/`TruncatedPacket`/`BadAdaptationField` | `ts parser rejects bad sync truncation and reserved afc` |

密码学正确性锚点：SHA-256/HMAC 采用 NIST/RFC 标准向量；AES-128 通过
FIPS-197 块向量与 NIST SP 800-38A CBC 首块向量；RSA-OAEP 测试使用
`tools/gen_test_fixture.js` 经 Node 内置 OpenSSL 生成的 RSA-2048 密钥与
OAEP-SHA256 密文，由本库原生大整数实现解密并还原固定 ESW，形成跨实现
已知答案校验。
