# RPKI-RTR C++17 同步与状态校验库

一个仅依赖 C++17 标准库的可嵌入实现，覆盖 RFC 8210（RPKI-RTR Protocol Version 1）
及 8210bis 风格的 Protocol Version 2 / ASPA PDU。库面向路由器控制面，提供流式
PDU 编解码、严格边界校验、RFC 1982 序列号检查、事务化路由表提交、会话绑定、
版本防降级和 Expire/Stale 状态管理。

## 构建与测试

在 macOS Clang C++17 环境下：

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j4
ctest --test-dir build --output-on-failure
```

也可以直接运行自包含测试二进制：

```sh
./build/rpki_rtr_tests
```

测试不依赖 GoogleTest、Catch2、Boost、OpenSSL 或任何第三方库。测试覆盖粘包/拆包、
逐字节畸形 PDU、固定长度、Flags、前缀与主机位、ASPA 排序、UTF-8、RFC 1982 回绕、
回滚拦截、半截批次回滚、Session ID 突变、版本降级、Router Key/ASPA 原子生效和
Stale 计时。

## 目录

- `include/rpki_rtr/rtr.hpp`：公共类型、记录模型、RFC 1982 工具、解码器和状态机 API。
- `src/rtr_codec.cpp`：二进制 PDU 解析、序列化、严格校验、UTF-8 校验和流式拆包。
- `src/rtr_session.cpp`：会话状态机、暂存事务、原子提交、重置请求和计时器状态。
- `tests/test_rtr.cpp`：零外部依赖单元测试。

## 快速使用

```cpp
#include "rpki_rtr/rtr.hpp"

using namespace rpki_rtr;

SessionOptions options;
options.preferred_version = ProtocolVersion::V2;

SessionMachine session(options);

// 返回需要通过 TCP 发送的 Reset Query。
std::vector<uint8_t> reset_query =
    session.begin_full_sync(ProtocolVersion::V2);

// 收到缓存端字节后直接喂入；内部 StreamDecoder 处理粘包和半包。
HandleResult result = session.push_bytes(received.data(), received.size());
if (!result.ok) {
    const ProtocolError& error = *result.error;
    // error.code：库内稳定判定码，采用任务验收编号。
    // error.wire_code：RFC 8210 Error Report 线上错误码。
    report_control_plane_failure(error);
}

// Session ID 突变或 Cache Reset 后，状态机会把 Reset Query 放入出站队列。
std::vector<uint8_t> outbound = session.drain_outbound();
send_to_cache(outbound);

// 只有合法 End of Data 后，active_table() 才会被整体替换。
const RouteTable& active = session.active_table();

// 使用系统时钟更新过期状态；也可以调用 set_now(unix_seconds) 做确定性测试。
session.tick();
if (session.stale()) {
    mark_dataset_stale_for_bgp_decision();
}
```

## 原子提交不变量

- `Cache Response` 打开一个批次：全量 Reset 批次使用空暂存表；Serial Query 增量批次
  复制当前生效表作为暂存候选。
- Prefix、Router Key、ASPA 的增删首先作用于独立暂存表，当前 `active_table()` 在
  End of Data 校验通过前保持不变。
- 重复宣告 Prefix/Router Key、撤销不存在记录会立即返回错误并丢弃整个暂存区。
- ASPA 按 Customer AS 作为唯一身份；Provider 列表变化属于规范允许的替换，
  完全相同的重复宣告仍按重复记录处理。
- End of Data 的 Serial 必须满足 RFC 1982 半空间前向规则；`0xFFFFFFFF -> 0` 和
  `0xFFFFFFFE -> 2` 均为前进，反向小距离判定为回滚。
- End of Data、版本和 Session 绑定全部通过后，暂存表通过移动赋值一次性成为生效表，
  随后更新 Serial 和计时器。

## 协议布局与校验范围

- IPv4 Prefix PDU 总长度固定 20 字节：8 字节公共头、Flags/PrefixLen/MaxLen/Reserved、
  4 字节 IPv4 前缀和 4 字节 ASN。
- IPv6 Prefix PDU 总长度固定 32 字节：8 字节公共头、4 字节控制字段、16 字节 IPv6
  前缀和 4 字节 ASN。
- v0 End of Data 固定 12 字节；v1/v2 End of Data 固定 24 字节，包含 Serial、
  Refresh、Retry、Expire。
- 计时器范围：Refresh `[1, 86400]` 秒，Retry `[1, 7200]` 秒，Expire `[600, 172800]` 秒。
- Router Key 负载顺序为 Flags、Reserved、20 字节 SKI、4 字节 ASN、变长 SPKI。
- v2 ASPA 布局为 Flags、Reserved、16 位 Provider Count、32 位 Customer ASN，
  后接严格升序且无重复的 32 位 Provider ASN 列表。
- Error Report 使用 16 位 Error Code、32 位内嵌 PDU 长度、原始错误 PDU、
  16 位 UTF-8 文本长度和 UTF-8 诊断文本。

## 错误码双层表示

题面给出的验收编号与 RFC 8210/IANA 线上 Error Code 在个别条目上顺序不同。为避免
二选一，库同时保留：

| 场景 | `DiagnosticCode` / `ProtocolError.code` | `WireErrorCode` / `wire_code` |
| --- | ---: | ---: |
| Corrupt Data | 0 | 0 |
| Invalid Request | 4 | 3 |
| Unsupported Protocol Version | 5 | 4 |
| Duplicate Announcement | 6 | 7 |
| Withdrawal of Unknown Record | 7 | 6 |
| Unexpected Protocol Version | 8 | 8 |

构造真正的 Error Report PDU 时使用 `WireErrorCode` 的 RFC 8210 数值；状态机和测试
断言使用 `ProtocolError.code` 中与任务验收描述一致的稳定诊断编号。
