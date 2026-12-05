# SDLS 空间数据链路安全引擎

纯 C++17 标准库实现的帧级安全引擎，面向星地测控地面站 TM/TC 前处理模块。实现覆盖
CCSDS 355.0-B-2 所要求的传输帧保护、安全关联（SA）状态裁决、认证加密、纯认证、
防重放和密钥生命周期管理，不依赖 OpenSSL 或任何第三方密码库。

## 功能

- 自行实现 AES-128 分组密码、AES-128-GCM 和 AES-128-CMAC。
- 16 字节认证标签；GCM 使用 12 字节 IV，CMAC 使用大端 64 位 SN。
- AAD 绑定主头固定字段和安全头；帧计数与空闲位按协议掩码。
- SA 状态机：`Unkeyed -> Keyed -> Operational -> Expired`。
- 接收端 1 到 1024 位抗重放滑动窗口，先认证后解密。
- 认证失败不清空窗口、不推进最高认证 SN，并清零输出明文缓冲区。
- SN 严格递增、达到可配置上限即锁定，禁止 64 位回绕复用 IV。
- `Rekey` 新 SPI 与旧 SPI 可短暂并存；`Expire`/`Delete` 立即擦除密钥并拒绝旧帧。
- 对截断帧、未知 SPI、通道越权、模式不匹配、重放和 SN 耗尽返回结构化错误码。

## 构建与测试

要求 macOS、Apple Clang（支持 C++17）和 CMake 3.16 或更高版本。

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

也可以直接运行测试二进制：

```sh
./build/sdls_tests
```

测试集包含 FIPS-197 AES-128、NIST GCM、RFC 4493 CMAC 标准向量，以及端到端帧保护、
跨 SCID/VCID 拦截、失败清零、乱序重放、窗口边界、SN 耗尽、Rekey/退役和完整状态机
跃迁测试。

## 快速使用

```cpp
#include "sdls/secure_frame.hpp"

sdls::SecurityEngine engine;

sdls::SaConfig config;
config.spi = 0x1234;
config.mode = sdls::SecurityMode::AuthenticatedEncryption;
config.allowed_channels = {{42, 3}};
config.replay_window_width = 64;
config.max_frame_count = 1'000'000;
config.tx_iv_prefix = {0x01, 0x23, 0x45, 0x67};

sdls::Aes128Key key = {/* 16 字节密钥 */};

engine.createSa(config);
engine.installKey(config.spi, key);
engine.activate(config.spi);

sdls::PrimaryHeader header;
header.version = 0;
header.spacecraft_id = 42;
header.virtual_channel_id = 3;

std::vector<std::uint8_t> plaintext = {/* 遥测或遥控数据 */};
auto secured = engine.protect(config.spi, header, plaintext);
if (!secured.ok()) {
    // secured.status.code / secured.status.message
}

auto recovered = engine.unprotect(config.spi, *secured);
if (!recovered.ok()) {
    // 已按错误码拒绝；不会返回不可信明文
}
```

需要显式指定发送序号时使用 `protectWithSequence()`。接收端可同时使用
`decryptInto()` 获得清零语义：认证失败时，调用者传入的输出向量会被调整为数据区
长度并全部置零。

## 帧布局

本工程使用题目要求的通用 8 字节内存主头，随后是安全头，尾部是 16 字节标签。

| 偏移 | 字段 |
|---|---|
| 0..1 | 版本 2 bit、Spacecraft ID 10 bit、VCID 3 bit、运行控制 1 bit |
| 2 | 主通道帧计数（AAD 掩码） |
| 3 | 虚拟通道帧计数（AAD 掩码） |
| 4..5 | Frame Length，大端 16 位，等于整帧字节数 |
| 6..7 | 空闲/保留位（AAD 掩码） |

安全头：

- 纯认证（`Authentication`，CMAC）：`SPI(2) || SN(8)`。
- 认证加密（`AuthenticatedEncryption`，GCM）：`SPI(2) || IV(12)`。
- GCM 的 IV 定义为 `4 字节 SA 固定前缀 || 8 字节大端 SN`，因此严格递增的 SN
  保证同一密钥下不重复使用 IV。

AAD 为主头（帧计数和空闲位清零）与完整安全头。GCM 对数据区加密并以
`AAD || 密文` 计算标签；CMAC 以 `AAD || 明文数据区` 计算标签。帧总长小于
“主头 + 安全头 + 16 字节标签”时返回 `TruncatedFrame`。

## 安全语义

- 只有 `Operational` SA 可用于业务帧；未知 SPI 或非运行态 SA 立即被拒绝。
- 解密前检查帧内 SPI 与 SA 绑定。SCID/VCID 不匹配直接返回 `ScidMismatch` 或
  `VcidMismatch`，不进入密码运算。
- GCM 先验证标签再解密；CMAC 先验证标签再释放明文。认证失败时窗口与 SA 状态不变。
- 接收窗口覆盖 `[highest - width + 1, highest]`。窗口左侧返回 `ReplayExpired`，
  窗口内已认证帧返回 `ReplayDuplicate`。
- 有效 SN 必须小于 `max_frame_count`；默认上限为 `UINT64_MAX`，因此
  `UINT64_MAX` 本身也会被拒绝，避免任何回绕路径。
- 发送 SN 必须严格大于该 SA 上一次发送 SN，防止同一 IV/SN 复用。
- `tx_iv_prefix` 由部署侧提供。同一 AES 密钥下应保证前缀唯一；`Rekey` 强制更换
  密钥材料，避免新 SA 的首帧与旧 SA 复用 IV。
- 纯加密且无认证的降级服务默认且始终拒绝，返回
  `UnauthenticatedModeForbidden`。本实现仅提供 CMAC 纯认证和 GCM 认证加密。
- `Rekey` 强制使用不同密钥材料；旧 SPI 在新 SPI 激活后仍可运行，直到显式
  `expire()`。`expire()` 与 `deleteSa()` 立即擦除 SA 密钥。

## 目录

```text
include/sdls/crypto.hpp        AES-GCM / CMAC 公开原语
include/sdls/secure_frame.hpp  帧编解码、SA 与安全引擎 API
src/aes.cpp                    AES-128
src/gcm.cpp                    GCM / CMAC
src/secure_frame.cpp           帧处理和生命周期/防重放
tests/test_sdls.cpp            自包含测试集
```

## 实现边界

这是面向地面站前处理的帧级安全子集实现：使用 16 字节标签、固定 12 字节 GCM IV、
10 位 SCID、3 位 VCID 和 16 位帧长度。若接入系统使用其它 CCSDS 355 配置（例如
4 字节 MAC、不同 IV 长度或 TC 专用主头），需要在 SA 配置与帧编解码层增加对应
profile，但不应绕过本工程的认证、窗口和密钥擦除不变量。
