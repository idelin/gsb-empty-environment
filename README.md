# PPP LCP C++17

面向 BRAS、专线隧道网关和嵌入式接入设备的零外部依赖 RFC 1661 LCP 库。
库包含 RFC 1662 异步 HDLC 帧编解码、FCS-16 核验、LCP 报文/选项编解码、
RFC 1661 十态事件自动机，以及可直接接入串口或隧道字节流的 `LcpEndpoint`
门面。

## 能力范围

- HDLC 异步字符映射：`0x7E` 标志、`0x7D` 转义、`(octet ^ 0x20)` 编码和
  32 位 ACCM 控制字符映射。
- PPP FCS-16：反射多项式 `0x8408`、初值 `0xFFFF`，发送时追加小端 FCS，
  接收时核验标准残差 `0xF0B8`。
- LCP 报文：Configure-Request/Ack/Nak/Reject、Terminate-Request/Ack、
  Code-Reject、Echo-Request/Reply、Discard-Request。
- 配置选项：MRU、ACCM、Magic-Number、Authentication-Protocol（PAP/CHAP
  数据），并严格解析选项长度和 LCP Length。
- 十个状态：`Initial`、`Starting`、`Closed`、`Stopped`、`Closing`、
  `Stopping`、`Req-Sent`、`Ack-Rcvd`、`Ack-Sent`、`Opened`。
- 双向协商：支持两端同时发送 Configure-Request 的交叉/并发收敛，支持
  Ack 先到或 Configure-Request 先到的两种顺序。
- Identifier 隔离：只有与当前未完成 Configure-Request 匹配的 Ack/Nak/
  Reject 才会驱动状态机；旧 Identifier 和重复响应计入统计并丢弃。
- Nak 循环防护：同一请求重复触发 Nak 且超过 `nak_reject_limit` 后，下一次
  对问题选项返回 Configure-Reject。
- Magic-Number 自环回检测：收到与本端最近请求相同的 Magic 时按 RFC 1661
  先返回不同 Magic 的 Nak；连续匹配达到 `loop_match_limit` 后进入终止流程，
  避免反射循环导致永久卡在协商阶段。
- Echo 保活：仅在 `Opened` 状态回复 Echo-Request，并回显 Magic 和数据。
- Terminate 拆除：主动 `close()` 发送 Terminate-Request 并进入 `Closing`；
  收到匹配 Terminate-Ack 后进入 `Closed`。对端在 `Opened` 发起终止时回复
  Terminate-Ack 并进入 `Stopping`。
- 确定性定时器：不创建线程，超时由 `advanceTime()` 或外部定时器调用驱动。

## 目录结构

- `include/ppp_lcp/framing.hpp`：FCS-16、ACCM/HDLC 编解码、PPP 帧封装。
- `include/ppp_lcp/packet.hpp`：LCP 报文和配置选项模型。
- `include/ppp_lcp/negotiator.hpp`：MRU/ACCM/Magic/认证策略和循环守卫。
- `include/ppp_lcp/machine.hpp`：十态 LCP 自动机和统计/事件回调。
- `include/ppp_lcp/endpoint.hpp`：字节流到 HDLC/LCP/自动机的嵌入门面。
- `src/`：对应实现。
- `tests/test_ppp_lcp.cpp`：无第三方测试框架的断言和协议场景测试。

## 构建与测试

要求 CMake 3.16+ 和支持 C++17 的编译器，无第三方依赖。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j2
ctest --test-dir build --output-on-failure
```

也可以直接运行测试程序：

```bash
./build/ppp_lcp_tests
```

测试覆盖 FCS 标准校验向量、全字节 ACCM 往返、逐字节流解码、坏 FCS/坏转义、
畸形选项、PAP/CHAP 协商、双端并发冲突、陈旧 Identifier、Nak 升级 Reject、
超时重传与失败、原始字节自环回、Raw HDLC 双端协商、Echo 保活和 Terminate
双向拆除。

## 嵌入示例

```cpp
#include "ppp_lcp.hpp"

using namespace ppp_lcp;

LcpNegotiationConfig negotiation;
negotiation.local_mru = 1500;
negotiation.local_accm = 0xFFFFFFFFu;
negotiation.fixed_magic = 0;  // 0 表示使用随机 Magic；测试可固定值
negotiation.offer_authentication = true;
negotiation.authentication_protocol = PPP_PROTOCOL_CHAP;
negotiation.authentication_data = {0x05};  // CHAP MD5

LcpMachineConfig machine;
machine.restart_timeout_ms = 3000;

LcpEndpoint lcp(negotiation, machine);
lcp.setRawOutputSink([](const ByteVector& frame) {
  // 写入 UART、HDLC 隧道或其他字节传输层。
  uart_write(frame.data(), frame.size());
});

lcp.open();
lcp.lowerUp();

// 传输层收到字节块时：
lcp.feedBytes(received_chunk);

// 周期性定时器，参数为距上次调用经过的毫秒数：
lcp.advanceTime(elapsed_ms);
```

若不使用 `setRawOutputSink()`，可调用 `lcp.takeRawOutput()` 取出编码后的
HDLC 帧。需要直接驱动纯自动机时，使用 `LcpMachine::receiveLcp()` 和
`LcpMachine::drainOutgoing()`。

## 集成说明

- 库不执行 I/O、不启动线程、不依赖网络或文件系统。
- `LcpEndpoint` 内部维护流式 HDLC 解码器，可多次喂入任意分块。
- 生产环境应保留随机 Magic，并通过事件回调观察 `StateChanged`、
  `LoopbackSuspected`、`StaleIdentifier` 和 `LayerUp/Down/Finished`。
- 默认重试参数遵循 RFC 常用值：Restart 3 秒、Configure 总发送 10 次、
  Terminate 总发送 2 次；均可通过 `LcpMachineConfig` 调整。
- 自环回安全终止是库在 RFC Magic 检测流程之上增加的有界防护；可将
  `terminate_on_loopback` 设为 `false`，仅通过回调上报疑似环回。
