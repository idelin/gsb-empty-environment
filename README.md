# APK Signature Guard

`apk_signature_guard` 是一个零外部依赖的 C++17 静态库，用于在内存中审计
Android APK 的 ZIP 布局、APK Signing Block、APK Signature Scheme v2/v3
签名结构以及 Android 三段式 1 MiB 分块内容摘要。

输入只读，不会改写调用方缓冲区。库自行实现 SHA-256，不依赖 OpenSSL、zlib
或任何第三方库。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

库目标为 `apk_signature_guard`，CMake alias 为
`apkguard::apk_signature_guard`。源码及测试统一使用
`-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译。

## API

```cpp
#include "apk_signature_verifier.h"

std::vector<std::uint8_t> apk = LoadUntrustedApk();
const apkguard::VerificationResult result =
    apkguard::VerifyApkSignatureV2V3(apk);

if (!result.ok()) {
  // result.error / result.message 可用于网关审计日志和拦截策略。
  return;
}

// result.content_digest         计算得到的 SHA-256 顶层内容摘要
// result.signing_block_offset   APK Signing Block 起始偏移
// result.central_directory_offset
// result.eocd_offset
// result.signer_count
// result.has_v2_signature / result.has_v3_signature
```

也可直接传入 `(const std::uint8_t* data, std::size_t size)`。

`VerificationErrorName()` 返回稳定的错误码名称，适合审计日志。

## 审计内容

### ZIP 定位与 Janus 防护

- 仅接受注释长度严格到达文件末尾的唯一 EOCD（`0x06054B50`）。
- 拒绝 EOCD 尾部附加字节、多个 EOCD 签名造成的定位歧义，以及 ZIP64
  sentinel/locator。
- 强制 `central_dir_offset + central_dir_size == eocd_offset`。
- 文件偏移 0 必须直接是 Local File Header（`0x04034B50`）。
- Central Directory 必须完整、连续地覆盖其声明区间。
- 所有 Central Directory 条目必须与 Local File Header 一一对应，文件名、
  flags、method、CRC 和大小一致；Local File Header 必须从 0 开始连续排列，
  不允许隐藏的未索引间隙或重叠。

### APK Signing Block

- 从 Central Directory 偏移向前校验 16 字节魔数 `APK Sig Block 42`。
- 校验前后两个 64 位 `size_of_block` 完全一致，尺寸不回绕、不越过文件起点，
  且块起点必须正好位于最后一个 ZIP 条目之后。
- 顺序消费全部 `(uint64 len, uint32 id, value)` 对，拒绝长度下溢/溢出、
  未消费尾部数据、非法截断和重复的 v2 `0x7109871a` / v3 `0xf05368c0` ID。
- 允许规范允许的未知扩展 ID，但不会跳过任何未声明字节。

### v2/v3 内容摘要

按 Android 规范独立处理以下三段：

1. `[0, signing_block_offset)`
2. Central Directory 原始字节
3. EOCD（将其中 `central_dir_offset` 临时替换为
   `signing_block_offset`）

每段按 `1048576` 字节切片，计算：

```text
chunk_digest = SHA-256(0xa5 || uint32_le(chunk_length) || chunk)
content_digest = SHA-256(0x5a || uint32_le(total_chunks) || chunk_digests)
```

随后解析 v2/v3 每个 signer 的长度前缀结构，包括 `signed_data`、digests、
certificates、additional attributes、signatures、public key，以及 v3 的
内层/外层 SDK 范围，并逐项比对声明摘要与重算摘要。

当前实现覆盖 SHA-256 系列 APK 签名算法 ID（RSA-PSS、RSA PKCS#1 v1.5、
ECDSA、DSA 及 verity 变体）。SHA-512 或其他未知摘要算法返回
`kUnsupportedDigestAlgorithm`。

### v3 回滚/剥离防护

采用网关严格策略：

- 每个 v2 signer 必须带有 `0x3ba06f8c` 防剥离属性。
- 存在 v2 签名时，v3 签名块也必须存在。
- 缺少属性返回 `kV3StrippingAttributeMissing`；v2 属性声明了 v3 但 v3
  块被移除时返回 `kV3SignatureStripped`。

该策略意味着仅含 v2 的旧 APK 会被拒绝。这是为了防止攻击者删除 v3 块后
降级到仍可通过摘要校验的 v2 签名。

## 测试覆盖

测试程序自行生成结构完整的 v2+v3 APK，并覆盖：

- 合法 v2+v3、v3-only 摘要验证，以及带 ZIP data descriptor 的条目
- 超过 1 MiB 的跨块内容以及单字节篡改导致的摘要失配
- Janus `dex\n035\0` 头部拼接
- EOCD 尾部夹带字节、多 EOCD 歧义
- Central Directory / EOCD 偏移欺骗
- Signing Block 前后尺寸不一致
- 重复 v2 / v3 block ID 走私
- 非法 pair 长度溢出
- v3 防剥离属性缺失与 v3 block 被剥离
- ZIP64 伪造
- SHA-256 标准测试向量（含一百万个 `a`）
- 随机字节变异与截断输入的崩溃/越界冒烟测试

## 安全边界

该库验证签名块的结构、内容摘要和回滚防护属性，但不执行 RSA/ECDSA/DSA
公钥密码学验签，也不校验证书链、信任锚或 Android 签名身份。因此它适合作为
APK 预处理/防篡改审计层；若网关需要确认“由谁签名”，仍需在可信环境中增加
X.509 证书链和公钥签名验证。
