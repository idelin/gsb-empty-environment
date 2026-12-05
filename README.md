# someipsec — SOME/IP / SOME/IP-SD 安全校验库

面向车载以太网中央网关的纯 C++17 安全校验库，**无任何外部依赖**（仅使用
C++ 标准库），内置 SHA-256 与 HMAC-SHA-256，用于在转发 AUTOSAR SOME/IP 与
服务发现报文前完成来源认证、防重放与分片走私防护。

## 安全目标

- 解析并严格校验 16 字节 SOME/IP 头：Service/Method ID、Length、
  Client/Session ID、Protocol Version（必须为 `0x01`）、Interface Version、
  Message Type 与 Return Code。
- 识别 SOME/IP-TP（Message Type 低位置 `0x20`），解析 4 字节 TP 头：
  28 位偏移（16 字节对齐）、3 位保留零位、More Segments 位。
- 在分片数量与总字节预算内重组，拒绝：
  - 偏移重叠 / 重复分片
  - 非零保留位与非 16 字节对齐偏移
  - 末片之后追加字节
  - 偏移加长度的 32 位整数溢出
  - 超分片数或超总字节预算
- 针对 `Service ID=0xFFFF`、`Method ID=0x8100` 的 SD 报文：
  - 解析 Reboot/Unicast 标志、Entries 与 Options 数组边界
  - 校验尾部 32 位新鲜度计数器与 32 字节 HMAC-SHA-256 标签
  - 按（Service ID, Client ID）追踪 Session ID 与 Reboot 翻转规则
  - 拦截未授权 OfferService、跨重启重放与尾随字节走私

## 目录结构

```
include/someipsec/
  types.hpp            SecError 错误码与 Result<T>/Result<void>
  codec.hpp            大端编解码原语
  sha256.hpp           FIPS 180-4 SHA-256（流式与一次性接口）
  hmac_sha256.hpp      RFC 2104 HMAC-SHA-256 与恒定时间比较
  someip_header.hpp    16 字节 SOME/IP 头解析/序列化
  tp_reassembly.hpp    TP 头解析、单流重组器与多流管理器
  sd_message.hpp       SD 头/Entries/Options/新鲜度/标签解析
  session_tracker.hpp  RPC Session ID 与 SD Reboot/新鲜度状态机
  security_gateway.hpp 统一网关门面、密钥与授权策略
  someipsec.hpp        伞形头文件
src/                   对应实现，编译为静态库 libsomeipsec.a
tests/                 零依赖迷你测试框架与 5 个测试套件
```

## 线格式与认证约定

### SOME/IP-TP 头（4 字节，大端）

| 位 31..4 | 位 3..1 | 位 0 |
| --- | --- | --- |
| 28 位偏移（16 字节对齐，单位为 16 字节） | 保留，必须为零 | More Segments |

重组按（Service ID, Method ID, Client ID, Session ID）四元组区分流，
支持乱序到达；末片（More=0）闭合后必须做到从偏移 0 起无缺口、无重叠覆盖，
否则保持 pending。重组完成后重建为去掉 TP 标志的标准 SOME/IP 数据报。

### SD 载荷（紧跟 16 字节 SOME/IP 头）

```
Flags(1) + Reserved(3) + Entries Length(4) + Options Length(4)
Entries Array（每条 16 字节）
Options Array（每条 2 字节 Length + 1 字节 Type + 载荷）
Freshness Counter(4)
HMAC-SHA-256 Tag(32)
```

Entry 字段偏移遵循 AUTOSAR FO R22-11：Type(0)、Index/Num 选项引用(1..4)、
Service ID(5..6)、Instance ID(7..8)、Major Version(8)、TTL(9..11, uint24)、
Minor Version(12..15, uint32)。

### HMAC 保护范围

标签对**除尾部 32 字节标签外的整个数据报**计算 HMAC-SHA-256，即覆盖固定
SOME/IP 头、SD 头、Entries、Options 与新鲜度计数器。任何头部或载荷篡改都会
导致 `BadMac`。标签比较使用恒定时间函数，避免时序侧信道。

## 防重放状态机

- RPC（非 SD）：Session ID 从 `0x0001` 起严格递增，`0xFFFF` 回绕到
  `0x0001`；重复值报 `Replay`，跳号报 `BadSession`，`0x0000` 非法。
- SD：
  - 首条已认证报文必须 `Reboot=1`；之后 Reboot 必须清零，重复置位报
    `RebootSequence`。
  - 32 位新鲜度计数器必须严格递增；重复或回退报 `Replay`。
  - 合法重启沿（`Reboot` 0→1）会重置该 Client 的 RPC 会话序列，但 **SD
    新鲜度高水位跨重启保留**，因此重启前的旧计数器在重启后仍被拒绝，
    阻断跨重启重放。
- 认证与授权先于状态更新执行，伪造报文无法污染本地状态。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

若环境中 `/usr/bin/ar` 是需要 Xcode 选择器的 shim，可显式指定命令行工具：

```sh
cmake -S . -B build \
  -DCMAKE_AR=/Library/Developer/CommandLineTools/usr/bin/ar \
  -DCMAKE_RANLIB=/Library/Developer/CommandLineTools/usr/bin/ranlib
```

测试套件（共 50+ 用例）：

- `crypto_test`：SHA-256 FIPS 向量、HMAC RFC 4231 用例、恒定时间比较
- `header_test`：SOME/IP 头与 TP 头字段、非法版本/类型/返回码/长度
- `tp_test`：有序/乱序重组、重叠、末片追加、溢出、预算与缺口处理
- `sd_test`：Entries/Options 边界、选项索引、尾随字节、会话状态机
- `gateway_test`：端到端认证、授权、重启防重放、欺骗拦截与 TP 通道

## 最小使用示例

```cpp
#include "someipsec/someipsec.hpp"

someipsec::GatewayConfig config;
someipsec::SecurityGateway gateway(config);
gateway.registerSource(/*clientId=*/0x42,
                       someipsec::HmacKey{/* 对称密钥 */});
gateway.authorizeOffer(0x42, /*serviceId=*/0x4711, /*instanceId=*/0x0001);

auto result = gateway.processDatagram(datagram.data(), datagram.size());
if (!result.ok()) {
    // 记录 someipsec::toString(result.error()) 并丢弃报文。
} else if (!result.value().datagram.empty()) {
    // 已认证/重组完成，可安全转发 result.value().datagram。
}
// datagram 为空表示 TP 流仍在等待更多分片。
```
