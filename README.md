# CI Plus SAC 安全通信库

面向数字电视主机与 CICAM 的可嵌入 C++17 静态库。实现严格 CI+ 内容控制
APDU 编解码、CI+ SAC 帧封装/解封、AES-128/CBC/CMAC/SHA-256，以及带
防降级、防重放、敏感明文拦截和异常清零的通道状态机。库只依赖 C++17
标准库，不使用 OpenSSL 或其他第三方密码库。

## 构建与测试

```sh
cmake -S . -B build -DBUILD_TESTING=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

静态库目标为 `ciplus_sac`（别名 `CIplus::SAC`）。编译开启
`-Wall -Wextra -Wpedantic`。CMake 在 Apple 平台会优先使用编译器同目录的
`ar`/`ranlib`，避免仅安装 Command Line Tools SDK 时 `/usr/bin/ar` 的
`xcrun` 间接调用问题。

## 公开接口

- `include/ciplus/apdu.h`：CI+ APDU 类型、严格编码与解码。
- `include/ciplus/crypto.h`：AES-128 块操作、CBC、RFC 4493 CMAC、SHA-256
  和常量时间比较。
- `include/ciplus/sac.h`：SAC 头部、密钥派生、帧封装与解封。
- `include/ciplus/channel.h`：`SacSession` 握手状态机、双计数器与内容
  控制策略。
- `include/ciplus/error.h`：无异常错误码与 `Status`。

所有输入输出均为 `std::vector<std::uint8_t>`；接口通过返回值报告错误，
不抛业务异常。

## APDU 编码

APDU 线上格式：

```text
apdu_tag[3] || length_field || datatype_nbr ||
  (datatype_id[1] || datatype_length[2] || datatype_value[datatype_length])*
```

支持的标签值为 `0x9F9001` 至 `0x9F900A`，对应 `cc_open_*`、`cc_data_*`、
`cc_sync_*` 与 `cc_sac_data_*`、`cc_sac_sync_*`。

`length_field` 只接受最短形式：`< 0x80` 使用单字节；`0x80..0xFF` 使用
`0x81` + 1 字节；`0x100..0xFFFF` 使用 `0x82` + 2 字节。拒绝 `0x80`
不定长编码、`0x83` 以上长度形式、非最短编码、长度越界、计数不一致和
任何尾随字节。

默认敏感 datatype 为 URI/拷贝控制 `0x01`、拷贝控制信息 `0x02`、
模拟保护位图 `0x03`、内容密钥更新 `0x04`。SAC 外层 APDU 使用
datatype `0x7E` 承载保护帧。

## SAC 线上帧

```text
wire = header[7] || AES-128-CBC(SEK, plaintext) || CMAC(SAK, header || ciphertext)

header    = message_counter[4] || (0x1 << 4 | protocol_version) || payload_len[2]
plaintext = header[7] || protected_payload || 0x80 || 0x00...00
```

`protected_payload` 是完整编码的内部 APDU；填充后长度必须是 16 字节整数
倍。CBC 使用全零 IV；完整性由覆盖清晰头部和密文的 16 字节 CMAC 提供。
清晰头部必须在成功认证后与解密得到的内部头部逐字段一致。

接收顺序固定为：结构长度检查 -> 常量时间 CMAC 校验 -> 协议版本检查 ->
解密 -> ISO/IEC 7816-4 填充检查 -> 内部头部/长度检查 -> 计数器检查。
CMAC 失败时不会执行解密，也不会写入任何输出明文。

密钥派生：

```text
SEK = AES-128-CMAC(KS, "CIPLUS-SEK" || AKH || N_Host || N_CICAM)
SAK = AES-128-CMAC(KS, "CIPLUS-SAK" || AKH || N_Host || N_CICAM)
```

## 会话状态机

允许的唯一前向路径：

```text
CLOSED -> OPENED -> AUTH_EXCHANGE -> SAC_ESTABLISHED -> TERMINATED
```

`TERMINATED` 是终态。`open()`、`begin_authentication()`、
`complete_authentication()` 校验 Host_ID、CICAM_ID、AKH、双向随机数、
协议版本和 `cc_system_id_bitmask` 基线。对端协议版本必须不低于策略值，
对端位图必须覆盖策略要求的位；重放或篡改任一握手字段都会终止会话。
握手证明为 `AES-128-CMAC(KS, transcript)`，必须由对端通过预认证链路
返回；它证明对端持有 `KS`，而不仅是回显公开字段。

进入 `SAC_ESTABLISHED` 后，业务 APDU 只能通过 `send_protected()`/
`receive_protected()` 或显式安全的 `send_plain()`/`receive_plain()` 处理。
明文路径只接受 `cc_data_*`/`cc_sync_*`，并拒绝默认敏感 datatype。

每个 `SacSession` 实例维护独立的发送计数器与接收高水位。接收帧要求
`message_counter > 已认证最高水位`。发送计数器从
`SessionOptions::initial_transmit_counter` 开始；若当前值为 `0xFFFFFFFF`
则拒绝继续发送并终止会话。CMAC 失败、非法填充、非法状态调用、协议
降级、身份/AKH/随机数不符、计数重放或耗尽都会立即进入 `TERMINATED`，
并以易失写方式清零 `KS`、`SEK`、`SAK`、随机数与握手摘要。

## 集成示例

```cpp
#include "ciplus/channel.h"

ciplus::channel::Policy policy;
policy.minimum_protocol_version = 2;
policy.required_cc_system_id_bitmask = 0x0003;

ciplus::channel::SacSession session(policy);
ciplus::channel::OpenContext open;
open.host_id = {/* ... */};
open.cicam_id = {/* ... */};
open.ks = {/* 16-byte pre-shared key */};
open.akh = {/* negotiated AKH */};
open.n_host = {/* fresh random 16 bytes */};
open.n_cicam = {/* fresh random 16 bytes */};
open.local_protocol_version = 2;
open.local_cc_system_id_bitmask = 0x000F;

session.open(open);
session.begin_authentication(peer_response);

ciplus::crypto::Block proof;
session.authentication_proof(proof);  // send to peer
session.complete_authentication(peer_proof);

std::vector<std::uint8_t> wire;
ciplus::apdu::Apdu inner = {/* content-control APDU */};
session.send_protected(ciplus::apdu::Tag::cc_sac_data_req, inner, wire);
```

`N_Host`、`N_CICAM` 必须来自每次新会话的 CSPRNG/预认证交换并保持唯一；
库不内置随机数源，也不跨进程保存已用随机数。`AKH`、双方身份与预共享
`KS` 的绑定应由上层证书/认证流程建立后传入。

## 测试覆盖

`tests/test_ciplus_sac.cpp` 包含：

- NIST AES-128 ECB/CBC、RFC 4493 CMAC 与 SHA-256 标准向量；
- APDU 最短长度、过短/过长/尾随输入、计数和数据长度边界；
- SAC `cc_sac_data`/`cc_sac_sync` 双向加密闭环；
- CMAC 篡改、畸形 `0x80` 填充、SAC 与握手协议降级；
- 明文 URI/内容密钥注入拦截、身份/AKH/随机数重放；
- 双向计数器重复/回退、`0xFFFFFFFF` 发送耗尽；
- 非法状态跳转、`TERMINATED` 终态和密钥清零状态。
