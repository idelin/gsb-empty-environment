# smb311_guard

`smb311_guard` 是面向企业文件存储网关、零信任 SMB 代理和协议数据面的
SMB 3.1.1（MS-SMB2）握手与加密帧核验库。它使用 C++17，无第三方依赖，
内置纯 C++17 SHA-512，提供公共头文件、静态库和单元测试。

库只负责协议结构、安全策略、Preauth Integrity 链和重放状态；AES-GCM
解密与认证由调用方回调完成。库不会保存密钥，也不实现 SMB 会话密钥派生、
签名、解压缩或 TCP 流重组。

## 已实现的安全边界

- NetBIOS 4 字节会话帧严格长度解析，拒绝类型错误、短帧、尾随数据和超限帧。
- 64 字节 `SMB2_HEADER` 全字段解析，魔数和 `StructureSize` 严格匹配。
- 复合帧 `NextCommand` 必须 8 字节对齐、严格前进、每个目标位置至少容纳
  完整 SMB2 头，并拒绝环路、重叠和越界。
- SMB 3.1.1 Negotiate Context 解析：
  `PREAUTH_INTEGRITY(0x0001)`、`ENCRYPTION(0x0002)`、
  `COMPRESSION(0x0003)`、`SIGNING(0x0008)`。
- 防降级策略强制响应选择 `Dialect=0x0311`，Preauth 仅允许 SHA-512，
  加密仅允许 AES-128-GCM/AES-256-GCM；重复、未知或格式不一致的上下文
  默认拒绝。
- 按 `H_i = SHA512(H_{i-1} || Message_i)` 维护连接级 Preauth Integrity
  链，覆盖 NEGOTIATE 和 SESSION_SETUP 请求/响应，排除最终
  `STATUS_SUCCESS` 的 SESSION_SETUP 响应。
- 52 字节 `SMB2_TRANSFORM_HEADER` 严格解析，`Flags` 必须精确等于
  `0x0001`，`Reserved` 必须为 0，`SessionId` 必须绑定到已建立会话。
- 16 字节 `SMB2_COMPRESSION_TRANSFORM_HEADER` 严格解析，
  `OriginalCompressedSegmentSize + Offset` 先按 64 位检查、再验证不得
  超过 32 位字段空间和实际帧尾，直接阻断 SMBGhost 式整数回绕。
- Nonce 历史按 `SessionId` 隔离；同一会话的 Nonce 一经成功认证即不可重用。
- 强制加密会话拒绝任何明文 `0xFE` 帧；默认也拒绝未加密的 `0xFC`
  压缩变换帧。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

库和测试均使用以下选项编译：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

## 公共接口

聚合头文件：

```cpp
#include "smb311/smb311.hpp"
```

主要接口：

- `smb311::parse_netbios_frame` / `parse_session_frame`：零拷贝帧解析。
- `smb311::parse_smb2_header` / `parse_smb2_frame`：头与复合链解析。
- `smb311::parse_negotiate_request` / `parse_negotiate_response`：
  Negotiate 固定结构、安全缓冲区和 Context 解析。
- `validate_negotiate_request` / `validate_negotiate_response`：
  SHA-512/GCM/Context 防降级策略。
- `smb311::PreauthIntegrity`：显式维护或一次计算完整 Preauth Hash 链。
- `smb311::parse_transform_frame`：52 字节加密变换头及载荷边界核验。
- `smb311::parse_compression_transform_frame`：压缩变换头及整数回绕核验。
- `smb311::NonceRegistry`：按会话维护 Nonce 防重放账本。
- `smb311::Smb311Guard`：串行处理 NetBIOS 帧的握手状态机、会话加密绑定、
  Nonce 防重放和可选解密回调。

解析结果中的 `ByteSpan` 不拥有内存。调用方必须保证原始网络缓冲区在读取
结果期间有效。

## 解密回调

强制加密策略默认启用，加密帧默认必须提供解密回调。回调收到的
`TransformCryptoContext` 包含：

- `cipher`：协商得到的 `0x0002`（AES-128-GCM）或 `0x0004`
  （AES-256-GCM）。
- `header_bytes`：完整的 52 字节变换头，可直接作为 AEAD AAD。
- `ciphertext`：变换头后的密文。
- `header.signature`：SMB 变换头中的 16 字节认证标签字段。

示例：

```cpp
smb311::Smb311Guard guard;

guard.set_decrypt_callback(
    [](const smb311::TransformCryptoContext& context,
       std::vector<std::uint8_t>& plaintext) {
        // 按 context.header.session_id 选择密钥，以 context.header_bytes
        // 为 AAD、context.ciphertext 为密文、context.header.signature
        // 为认证标签执行 AEAD 解密，并将明文写入 plaintext。
        return smb311::success();
    });

auto result =
    guard.process(netbios_frame, smb311::Direction::client_to_server);
if (!result) {
    // result.error().code / offset / detail
}
```

库会检查认证后的明文长度必须等于 `OriginalMessageSize`，并再次解析明文
SMB2 帧，要求每个 SMB2 消息的 `SessionId` 与变换头一致。回调必须自行完成
AES-GCM 认证；仅在认证成功后，库才记录 Nonce。

## Preauth Integrity 使用

`Smb311Guard` 在握手状态机内自动更新连接级哈希。也可单独使用：

```cpp
std::vector<smb311::ByteSpan> messages = {
    negotiate_request,
    negotiate_response,
    session_setup_request,
    status_more_processing_response,
    final_session_setup_request,
    // 最终 STATUS_SUCCESS 响应不加入
};

auto hash = smb311::PreauthIntegrity::compute(messages);
```

`Message_i` 必须是从 SMB2 Header 开始到消息末尾的完整字节，不包含 NetBIOS
4 字节前缀。默认初始值为 64 个零字节。

## 状态与资源限制

- 一个 `Smb311Guard` 对应一条按顺序处理的 SMB 连接，调用方需串行化访问。
- 默认每个会话最多记录 1,048,576 个 Nonce，最多 4,096 个会话。达到上限
  时返回 `resource_limit`，不会淘汰旧 Nonce 而削弱重放保护。
- 默认最大 NetBIOS/SMB2 原始消息为 16 MiB，复合消息最多 64 段。
- `Smb311Guard::close_session()` 会同时删除会话绑定和对应 Nonce 历史。
- `Smb311Guard::reset()` 重置连接状态、Preauth 哈希、会话和 Nonce 账本。

## 测试覆盖

`tests/smb311_tests.cpp` 覆盖：

- SHA-512 标准向量、一百万字节向量和分段更新。
- SMB 3.1.1 完整 Preauth Hash 链及最终成功响应排除；链结果使用独立硬编码
  期望值固定。
- Negotiate 四类 Context、SHA/GCM 防降级、重复/畸形 Context。
- 复合帧对齐、越界、重叠和环路。
- 加密变换头 Flags、长度、会话绑定和 Nonce 重放。
- 握手完成后强制加密会话的明文 SMB2 降级。
- 压缩变换头的 `OriginalMessageSize + Offset` 32 位溢出及越界。
- Nonce 账本的跨会话隔离和容量限制。
