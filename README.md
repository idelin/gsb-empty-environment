# apkguard — APK 签名块与 ZIP 结构完整性审计库

纯 C++17 实现的 Android APK 入库安全审计库，无任何外部依赖，内置 SHA-256
与 CRC-32。直接读取原始 APK 字节缓冲区，在 `-std=c++17 -Wall -Wextra
-Wconversion -Werror` 下零告警编译。公钥/签名验签不内置任何非对称密码学，
统一通过调用方回调 `apkguard::SignatureVerifier` 注入（生产管线可对接
RSA/ECDSA/DSA 平台密码栈）。

目标是在应用商店入库环节彻底阻断：

- **Janus 前缀 DEX 注入**（在偏移 0 的第一个 LFH 之前拼接恶意 DEX）；
- **ZIP 双目录 / 重复条目走私**（重复 `classes.dex`、`AndroidManifest.xml`，
  LFH 与 CD 字段不一致，注释中伪造 EOCD 签名）；
- **APK v3 → v2 降级剥离**（声明 `X-Android-APK-Signed: 3` 或携带
  `0xbeeff00d` 剥离保护属性，但 v3 块 `0xf05368c0` 被删除）；
- **v3 密钥轮换链断裂 / SDK 区间空洞**（Proof-of-Rotation `0x3ba06f8c`
  链接校验、证书链头与当前签名证书一致性、`minSDK/maxSDK` 覆盖无空洞）；
- **签名块尺寸整数溢出 / 重复关键块 / 摘要重算不一致**。

## 目录结构

```
include/apkguard/
  apkguard.hpp    umbrella 头文件
  issue.hpp      AuditIssue 与稳定错误码（IssueCode::*）
  byteio.hpp     越界检查的小端 Reader/Writer、ByteView
  sha256.hpp     内置 SHA-256（FIPS 180-4）+ 定长比较
  crc32.hpp      ZIP CRC-32
  zip.hpp        EOCD 严格定位、CD/LFH 解析与交叉校验模型
  signing.hpp    APK Signing Block / v2/v3 Signer / POR 模型与解析接口
  merkle.hpp     1 MiB 分块两级 Merkle 摘要（0xa5 / 0x5a 前缀）
  audit.hpp      AuditOptions / AuditReport / auditApk 编排 API
src/
  zip.cpp        ZIP 层解析与全部结构校验
  signing.cpp    签名块容器与 v2/v3/POR 二进制编解码
  audit.cpp      审计流水线、回调验签、轮换链与降级策略
tests/
  apk_builder.hpp   字节精确的合规 v2/v3 APK 合成器与攻击变换
  test_apk_guard.cpp 17 组单元测试 / 95 项断言（含任务要求的 5 类场景）
tools/
  apk_audit_cli.cpp 命令行审计工具（含 --mock-verify 测试回调）
CMakeLists.txt   构建静态库 apkguard、apkguard_tests、apkguard_cli + ctest
Makefile         无需 CMake 的直接严格构建（make test）
build.sh         cmake 配置 + 严格构建 + ctest 一键脚本
```

## 构建与测试

要求 C++17 编译器（已在 Apple Clang 21 / Command Line Tools 验证）与
CMake ≥ 3.16（或直接使用 Makefile）。

```bash
# 方式一：CMake（推荐，含 ctest）
./build.sh                       # 产物在 build-cmake/，自动运行 ctest
# 或手动：
cmake -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure

# 方式二：Makefile（直接使用强制严格标志）
make test                        # 构建并运行全部单元测试
make                             # 构建 build-make/apkguard_tests 与 build-make/apk-audit
make fixtures                    # 导出 8 个合成 APK 到 ./fixtures
```

单独验证库的严格编译：

```bash
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude -c src/zip.cpp
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude -c src/signing.cpp
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude -c src/audit.cpp
```

## 库 API 用法

```cpp
#include "apkguard/apkguard.hpp"

using namespace apkguard;

// 调用方注入公钥验签：生产环境在此对接平台密码库。
AuditOptions options;
options.verifier = [](const VerifyContext& ctx) -> bool {
    // ctx.algorithmId 为 APK 签名算法 ID（如 0x0103 RSASSA-PKCS1 SHA-256、
    // 0x0201 ECDSA SHA-256 ...）；ctx.signedData 是被签名的 canonical
    // signed_data 字节；ctx.signature 为签名；ctx.credential 为主签名者
    // SPKI 公钥（轮换链接时为上一级证书字节）。
    return MyPlatformVerify(ctx);
};
options.xAndroidApkSigned = "2, 3";   // 来自 META-INF/*.SF 的属性或入库网关声明
// options.parseSfDeclarations = true; // 自动读取 stored META-INF/*.SF

const AuditReport report = auditApk(apkBytes.data(), apkBytes.size(), options);
if (!report.passed) {
    for (const AuditIssue& issue : report.issues) {
        // issue.code 例如 JANUS_PREFIX_BEFORE_FIRST_LFH、
        // DUPLICATE_CRITICAL_ZIP_ENTRY、EOCD_FORGED_SIGNATURE_IN_COMMENT、
        // V3_DOWNGRADE_STRIPPED、SDK_COVERAGE_GAP ...
        LogReject(issue.code, issue.message, issue.offset, issue.detail);
    }
}
```

不提供回调时，库仍完成全部结构、摘要重算与策略校验，仅跳过密码学验签并在
报告中标记 `signatureCheckPerformed=false`。

命令行：

```bash
build/apkguard_cli app.apk --declared "3" --mock-verify   # 人类可读报告
build/apkguard_cli attack.apk --codes                     # 仅输出错误码，拒绝时退出码 1
```

`--mock-verify` 使用与单元测试夹具一致的确定性测试回调
（`signature = SHA-256(signed_data || credential)`），仅用于演示/自检；
真实验签必须由嵌入方注入。

## 审计流水线与规范要点

1. **ZIP/EOCD 严格定位**：在文件尾部 `22 + 65535` 窗口内倒序查找
   `PK\x05\x06`；候选 EOCD 必须满足 `offset + 22 + commentLength == 文件长度`
   （注释长度恰好覆盖到 EOF），且其声明的 CD 偏移/尺寸指向签名为
   `PK\x01\x02`、`cdOffset + cdSize == eocdOffset` 的 Central Directory。
   权威 EOCD 注释中若再出现 EOCD 签名，直接报
   `EOCD_FORGED_SIGNATURE_IN_COMMENT`。ZIP64 哨兵按失败关闭处理。
2. **偏移 0 即第一个 LFH**：缓冲区首 4 字节必须是 `PK\x03\x04`，否则报
   `JANUS_PREFIX_BEFORE_FIRST_LFH` 并给出首个 LFH 实际偏移。
3. **CD/LFH 一致性与重复条目**：逐条解析 CD（46 字节定长头 + 名称/extra/
   注释），按 `localHeaderOffset` 定位 LFH（30 字节定长头），逐字段比对
   文件名原始字节、压缩方式、CRC-32、压缩/未压缩尺寸，并做边界检查；
   同名条目（尤其 `classes.dex`、`AndroidManifest.xml`）一律拒绝。
4. **APK Signing Block**：CD 正前方按 `[u64 size][pairs][u64 size][16 字节
   魔数 "APK Sig Block 42"]` 解析（尾 24 字节为 `u64 size + magic`，
   魔数紧贴 CD）。前后两个 size 必须相等；所有长度运算做溢出/越界检查；
   任意块 ID 重复即拒绝（含未知块）。提取 v2 `0x7109871a`、v3
   `0xf05368c0` 的 signers、digests、certificates、signatures、public key
   与 additional attributes。容器长度字段为 uint64，v2/v3 值内部长度前缀
   按 APK 规范使用 uint32 小端。
5. **两级 Merkle 摘要**：保护段为第 1 段（文件首到 Signing Block 起点的
   ZIP 内容）、第 3 段（CD）、第 4 段（EOCD，其 CD 偏移字段改写为
   Signing Block 起点）。**每段独立**按 `1048576` 字节切分（段边界强制
   分块，末块可短）；块摘要 `SHA-256(0xa5 || u32LE(chunkLen) || chunk)`，
   顶层 `SHA-256(0x5a || u32LE(chunkCount) || 各块摘要拼接)`。重算值与
   每个 signer `signed_data.digests` 中的 32 字节摘要常量时间比较。
6. **v3 轮换链与 SDK 区间**：解析额外属性 `0x3ba06f8c` 的 levels
   （每级含链接 signed_data、证书、算法 ID、flags、链接签名）；通过回调
   校验每个轮换链接（以上一级证书为验证凭证），校验末级证书与 v3 主签名
   证书一致；解析各级 signed_data 的 `minSDK/maxSDK`，合并相邻/重叠区间后
   检查对目标 API 窗口的覆盖无空洞（`SDK_COVERAGE_GAP`）。v3 signer 的
   外层 `minSDK/maxSDK` 副本必须与 signed_data 内签名值一致。
7. **防降级策略**：汇总 `X-Android-APK-Signed` 声明（调用方传入、
   `META-INF/*.SF` 中 stored 条目的属性解析、或逗号分隔 ID）与 v2
   signed_data 内剥离保护属性 `0xbeeff00d`（u32LE 最高方案号）。声明/保护
   要求方案 3 而 v3 块缺失时，分别报 `V3_DOWNGRADE_STRIPPED`（头部/SF
   声明）或 `STRIPPING_PROTECTION_VIOLATION`（二进制属性）。

## 测试矩阵

`apkguard_tests` 覆盖（`tests/test_apk_guard.cpp`）：

- SHA-256 / CRC-32 标准向量；Merkle 分块边界与独立参考实现一致性；
- 合规 v2 APK 摘要验证 + 回调验签通过；
- 合规 v3 + 三级 Proof-of-Rotation + 连续 SDK 区间 + `.SF` 声明端到端通过；
- >2 MiB 条目触发多块（chunkCount=5）摘要验证；
- 偏移 0 拼接 128 字节 DEX 前缀的 Janus 攻击拦截（并报告首个 LFH 偏移）；
- 重复 `classes.dex`（关键条目）与重复普通条目 ZIP 走私拦截；
- EOCD 注释内嵌伪造 `PK\x05\x06` 拦截，无伪造注释的对照组通过；
- 物理剥离 v3 块（重算块尺寸/CD 偏移/EOCD）后，按 `X-Android-APK-Signed:
  3` 与仅靠 `0xbeeff00d=3` 两条路径均判降级；完整 v2+v3 对照组通过；
- 声明 `3` 但仅有 v2 块直接判降级；
- 轮换 SDK 区间空洞、轮换链接签名篡改、主签名篡改、块 size 整数溢出、
  未知重复块 ID、LFH/CD 字段篡改、`.SF` 头部解析等负向用例。

合成夹具可通过 `apkguard_tests --dump <dir>` 导出，配合
`apkguard_cli --mock-verify` 做手工端到端复核。

## 设计约束

- 仅依赖 C++17 标准库；不使用异常做解析控制流（解析器以 `bool` +
  `IssueList` 报告），回调异常在审计边界捕获并转为错误码。
- 所有解析均为有界读取，拒绝越界、整数溢出与自相矛盾的长度字段；
  审计默认失败关闭（fail-closed）。
- 不实现 RSA/ECDSA 等非对称算法：验签策略由嵌入方通过回调注入，
  库负责精确提供 canonical `signed_data`、签名、算法 ID 与公钥/证书上下文。
