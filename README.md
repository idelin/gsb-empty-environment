# OSPFv2 HMAC-SHA-256 认证组件

纯 C++17 标准库实现的 OSPFv2 密码学认证库，无 OpenSSL 等外部依赖。内部包含
流式 SHA-256、HMAC-SHA-256、OSPFv2 报头解析、认证尾块处理、LLS 边界识别、
密钥有效期管理和按邻居/报文类型隔离的重放窗口。

## 认证线格式

本组件使用 RFC 5709 的 `AuType = 2` 和 SHA-256 摘要：

```text
+---------------------------------------------------+ 0
| OSPFv2 header, 24 bytes                            |
| version=2, type, length, router ID, area ID,       |
| checksum=0, AuType=2, reserved, KeyID, AuthLen=32, |
| 32-bit cryptographic sequence number               |
+---------------------------------------------------+ 24
| OSPF packet body                                   |
+---------------------------------------------------+ packet_length
| optional LLS block (Options L-bit = 0x10)          |
+---------------------------------------------------+ packet_length + lls_bytes
| 32-byte HMAC-SHA-256 authentication trailer        |
+---------------------------------------------------+ total_length
```

`Packet length` 不包含 LLS 块和认证尾块，LLS 块长度以 32 位字为单位，
必须精确填满 OSPF 报文和认证尾块之间的空间。Options 中 L 标志仅在
Hello 和 Database Description 报文中生效。

计算 HMAC 时，认证尾块位置填入 32 字节 Apad：默认由
`0x878FE1F3` 重复 8 次；如果传入 IP 源地址，则前 4 字节为源地址、
后 28 字节为 `0x878FE1F3` 重复 7 次，对应 RFC 7474 的 IP 头绑定。
HMAC 输入覆盖“报头 + 报文体 + LLS + Apad 尾块”。

## 重放窗口

32 位序列号按 `高 16 位重启计数 + 低 16 位包计数` 解释。状态按
`(Area ID, Router ID, Packet Type)` 三元组独立维护：

- 同一重启计数内，序列号必须严格递增。
- 重启计数增大时，允许在新的计数窗口内重置低位计数。
- 默认 `restart_window = 1`，超过窗口的跳跃拒绝。
- 摘要验证、LLS 校验和序列号检查全部通过后才提交窗口状态。

密钥环支持同一时间段内多个 KeyID 并存。发送端默认选择“有效期开始时间
最新”的密钥，便于平滑轮换；接收端严格按报文 KeyID 查找有效密钥，
未知、未生效或已过期密钥均丢弃。

## 主要 API

- `ospf::Sha256`、`ospf::HmacSha256`：流式密码学原语。
- `ospf::parse_packet`：解析 24 字节报头、定位 LLS 和认证尾块。
- `ospf::KeyRing`：添加带有效期的密钥，支持重叠 KeyID。
- `ospf::AuthEngine::verify`：验签、检查 LLS、执行密钥与重放策略。
- `ospf::AuthEngine::sign`：写入认证字段、填充 Apad 并生成尾块摘要。

```cpp
ospf::KeyRing ring;
ring.add(1, old_secret, valid_from, valid_until);
ring.add(2, new_secret, overlap_start, extended_until);

ospf::AuthEngine engine(std::move(ring));
auto result = engine.verify(packet.data(), packet.size(), source_ip);
if (!result) {
    // result.error 可用于日志和告警
}
```

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

测试覆盖 SHA-256/HMAC-SHA-256 标准向量、Hello/DBD/LSU 多报文验签、
LLS 完整性和长度走私、AuType 降级、Auth Data Len 越界、摘要篡改、
KeyID 重叠轮换、过期/未生效密钥、按邻居和报文类型隔离的序列号回退，
以及重启计数窗口。
