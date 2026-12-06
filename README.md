# SCP03 Host-Side Module

无外部依赖的 C++17 GlobalPlatform Amendment D（SCP03）主机侧模块，包含：

- FIPS-197 AES-128 分组加密
- NIST SP 800-38B AES-CMAC
- SCP03 的 NIST SP 800-108 计数器模式 KDF（1 字节计数器、2 字节 L）
- INITIALIZE UPDATE 响应与 EXTERNAL AUTHENTICATE 指令 APDU 编解码
- S-ENC、S-MAC、S-RMAC 会话密钥及 Card/Host Cryptogram 派生
- 双向认证状态机、C-MAC 链接、C-DEC 指令加密、序列计数器防重放

## Build

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

依赖仅为 CMake 3.16+ 和支持 C++17 的编译器。安装后可通过
`find_package`/`scp03::scp03` 集成，公共头文件为
`include/scp03/scp03.hpp`。

## Integration

```cpp
#include "scp03/scp03.hpp"

scp03::ChannelConfig config;
config.staticEncKey = { /* 16-byte Key-ENC */ };
config.staticMacKey = { /* 16-byte Key-MAC */ };
config.expectedKeyVersion = 0x01;
config.securityLevel =
    scp03::kSecurityCmac | scp03::kSecurityCDec |
    scp03::kSecurityRmac | scp03::kSecurityRenc;
config.minimumSecurityLevel = config.securityLevel;
config.requireSequenceCounter = true;

scp03::SecureChannel channel(config);
std::array<std::uint8_t, 8> hostChallenge = { /* 8 random bytes */ };

scp03::Bytes initializeUpdate;
if (!channel.beginSession(hostChallenge, initializeUpdate)) {
    return;
}

scp03::Bytes externalAuthenticate;
if (!channel.processInitializeUpdateResponse(cardResponse, externalAuthenticate)) {
    return;
}
if (!channel.confirmExternalAuthenticate(cardStatusWord)) {
    return;
}

scp03::Bytes protectedCommand;
if (!channel.wrapCommand(commandApdu, protectedCommand)) {
    return;
}
```

`cardStatusWord` 为 EXTERNAL AUTHENTICATE 响应的完整状态字（通常为
`90 00`）。`cardResponse` 可为 29/32 字节响应数据，也可为带 `90 00`
的完整响应 APDU；其他长度或非成功状态字均被拒绝。

## Security Behavior

- KDF 标签固定为 `0x00/0x01/0x04/0x06/0x07`；S-RMAC 从静态
  Key-MAC 派生。
- Card Cryptogram 使用常量时间比较，失败后清零会话密钥并回到空闲态。
- 响应中的 Key Version、SCP identifier 与参数 `i` 均校验；版本错配立即
  重置信道。
- 安全级别只接受 C-MAC/C-DEC/R-MAC/R-ENC 合法位组合，并与
  `minimumSecurityLevel` 逐位比较；任一位降级均拒绝。
- 可选 3 字节序列计数器在认证成功后提交为单调递增水位；重放响应在
  Card Cryptogram 校验后、认证完成前被拒绝。
- 未认证状态下调用 `wrapCommand()` 返回 `NotAuthenticated` 并重置信道。
- C-MAC 初始链接值为 16 字节全零；EXTERNAL AUTHENTICATE 成功后，
  `commandMacChainingValue()` 保存完整 16 字节链接值，后续指令使用
  8 字节截断 C-MAC。
- C-DEC 使用 S-ENC、从 1 开始的加密计数器与 ISO/IEC 9797-1 M2 填充，
  先加密再对密文计算 C-MAC。
- 所有解析失败、密码文失败、状态字失败、重放或安全级别失败都会调用
  `reset()`；重放计数器水位不会被失败路径污染。

## Tests

`tests/test_scp03.cpp` 覆盖：

- FIPS-197 AES-128 与 RFC 4493 AES-CMAC 标准向量
- SCP03 KDF 会话密钥/Cryptogram 固定向量
- INITIALIZE UPDATE/EXTERNAL AUTHENTICATE 编解码与固定 C-MAC
- 双指令 C-MAC 链接及 C-DEC 指令封装
- Card Cryptogram 篡改、Key Version 错配
- C-MAC/C-DEC/R-MAC/R-ENC 逐级降级与保留位拒绝
- 序列计数器重放、短截断 APDU、未认证保护指令拒绝
