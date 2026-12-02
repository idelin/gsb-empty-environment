# 802.11r FT WLC 核验库（C++17）

`ft_wlc` 是一个仅依赖 C++17 标准库的无线控制器认证宿主核验库，用于解析 IEEE 802.11r Fast BSS Transition 的 RSNE、MDIE、FTIE，派生 FT 三层密钥，校验 FTIE MIC，并维护按 `(STA-MAC, Target-BSSID)` 索引的四阶段漫游状态。

库不链接 OpenSSL 或其他第三方密码库。HMAC-SHA256 KDF 通过调用方注入的回调执行；库内同时提供纯 C++ 的 SHA-256/HMAC-SHA256、AES-128-CMAC 和 `builtinHmacSha256Callback()`，便于测试和无外部依赖部署。生产宿主可将回调适配到 OpenSSL、平台 Crypto API 或硬件密码模块。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

也可以直接运行：

```sh
./build/ft_wlc_tests
```

CMake 目标包括：

- `ft_wlc::ft_wlc`：静态库 `libft_wlc.a`，公共头位于 `include/ft_wlc/`。
- `ft_wlc_tests`：无第三方测试框架的断言可执行文件，并注册到 CTest。

## 主要模块

- `include/ft_wlc/bytes.hpp`、`src/bytes.cpp`：字节视图、LE/BE 编解码、MAC、十六进制和常量时间比较。
- `include/ft_wlc/ie.hpp`、`src/ie.cpp`：IE 序列解析，RSNE/MDIE/FTIE 解码，FTIE 子元素边界与重复 KH-ID 检查，MIC Element Count 校验。
- `include/ft_wlc/crypto.hpp`、`src/crypto.cpp`：注入式 HMAC-SHA256 KDF、内置 SHA-256/HMAC-SHA256、RFC 4493 AES-128-CMAC。
- `include/ft_wlc/keys.hpp`、`src/keys.cpp`：`PMK-R0 -> PMKR0Name -> PMK-R1 -> PMKR1Name -> PTK` 派生及 KCK/KEK/TK 拆分。
- `include/ft_wlc/mic.hpp`、`src/mic.cpp`：按 `STA-MAC || AP-MAC || TransactionSeqNum || RSNE || MDIE || FTIE(MIC=0) || RIC` 构造签名数据，计算并常量时间校验 MIC。
- `include/ft_wlc/session.hpp`、`src/session.cpp`：漫游会话表、阶段迁移、跨帧绑定一致性和 SNonce/ANonce 重放历史。
- `include/ft_wlc/frame.hpp`、`src/frame.cpp`：原始 802.11 管理帧头解析、认证/重关联帧类型识别和 IE 区域定位。
- `include/ft_wlc/verifier.hpp`、`src/verifier.cpp`：串联解析、计数、状态检查、名称绑定、密钥派生和 MIC 校验的门面。

## 线上字段约定

- IE 使用标准 `Element ID | Length | Payload` TLV；RSNE 中的计数和版本字段按小端序解析，MAC 与 Suite OUI 按线上字节序保留。
- RSNE ID 为 `48`，要求 AKM 包含 `00-0F-AC:3`（FT-802.1X）或 `00-0F-AC:4`（FT-PSK）；PMKID Count 与每个 16 字节 PMKID 必须完整匹配 RSNE 长度。
- MDIE ID 为 `54`，载荷严格为 3 字节：2 字节 `MDID` 和 1 字节 FT Capability and Policy。
- FTIE ID 为 `55`。`MIC Control` 按小端 16 位值解析：线上第二字节是数值高字节，即受保护元素计数；线上第一字节是低字节/RSN 扩展。
- FTIE 固定区为 2 字节 MIC Control、16 字节 MIC、32 字节 ANonce、32 字节 SNonce，共 82 字节载荷；其后按 `Sub-ID | Length | Data` 解析 `R1KH-ID(1)`、`GTK(2)`、`R0KH-ID(3)`、`IGTK(4)`。
- 所有 FTIE 子元素必须完整位于 FTIE 边界内；`R0KH-ID` 和 `R1KH-ID` 不得重复。
- MIC 覆盖完整 tagged IE（包含 Element ID 和 Length）。计算前将完整 FTIE 中 MIC 字段的 16 字节置零；该字段位于完整 FTIE 偏移 4。
- 本库 FT KDF 配置按任务要求使用小端 16 位迭代计数和小端 16 位输出位长，块结构为 `le16(counter) || label || 0x00 || context || le16(output_bits)`，每个块调用注入的 HMAC-SHA256 回调。

## 状态机与安全拒绝

会话键为 `(STA-MAC, Target-BSSID)`。阶段顺序为：

```text
FT Auth Req -> FT Auth Resp -> Reassoc Req -> Reassoc Resp -> Complete
```

每个已提交会话保存 `MDID`、`R0KH-ID`、`R1KH-ID`、`SNonce`、`ANonce`。后续帧必须与当前事务严格一致；完成后的 SNonce/ANonce 进入已消费历史，重放旧 Auth Request 会返回 `ReplayedSNonce` 或 `ReplayedANonce`。

核验顺序为：结构解析 -> RSNE/AKM/PMKID -> MDIE/FTIE 与子元素边界 -> MIC Element Count -> 状态机预检 -> 密钥派生 -> PMKR0Name/PMKR1Name 绑定 -> MIC 常量时间校验 -> 提交状态。任一环节失败都不会推进状态表。

## 快速使用

```cpp
#include "ft_wlc/ft_wlc.hpp"

ft_wlc::FtVerifierConfig config;
config.hmac = ft_wlc::builtinHmacSha256Callback(); // 或适配 OpenSSL HMAC-SHA256
config.rootKey = rootPmkOrMsKDerivedKey;           // 32 字节 PMK/XXKey
config.ssid = ssidBytes;
config.micAlgorithm = ft_wlc::MicAlgorithm::AesCmac128;

ft_wlc::FtRoamingVerifier verifier(config);
ft_wlc::FtFrameInput input;
input.rawFrame = ftManagementFrameBytes;           // 完整 802.11 管理帧

ft_wlc::FtVerificationReport report;
ft_wlc::Status status = verifier.process(input, report);
if (!status) {
    // status.code / status.message 可直接映射到 WLC 拒绝原因。
}
```

也可以设置 `input.ieSequence` 并显式提供 `kind`、`staMac` 和 `targetBssid`，直接核验已定位的 IE 序列。

## 测试覆盖

`tests/test_ft_wlc.cpp` 包含 129 个断言，覆盖：

- SHA-256、HMAC-SHA256 和 RFC 4493 AES-CMAC 已知向量。
- 注入式 KDF 的小端计数器/输出位长编码与多块调用。
- `FtKeyEngine` 确实通过调用方注入的 HMAC-SHA256 回调完成全部层级派生。
- 合法 FT 漫游的四个原始管理帧、密钥派生、PMKID 绑定、AES-CMAC MIC 和阶段迁移。
- `PMKR0Name` 跨 `MDID` 绑定失败，并通过关闭名称检查证明 MIC 本身有效。
- MIC Element Count 从 3 篡改为 4 后被计数校验拒绝。
- 完整漫游后重放已消费的 `SNonce`。
- FTIE 子元素声明长度越过 FTIE 边界。
- 重复 `R0KH-ID`、HMAC-SHA256 MIC 路径和原始管理帧端点解析。

本库负责 FT 元素核验、密钥层级和防重放；不包含 802.1X/EAP、PSK PBKDF2、R0KH/R1KH 网络分发或 GTK/IGTK 密钥解封装，这些由宿主认证面和密钥分发层提供。
