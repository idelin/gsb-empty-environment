# SCMI v3.2 多租户邮箱仲裁组件

本目录提供一个仅依赖 C++17 标准库的 ARM SCMI v3.2（DEN0056）共享内存邮箱解析与多代理权限仲裁组件，面向 SCP 通信宿主中的租户隔离、通道串行化和快速通道门铃归属校验。

## 实现内容

- 解析 SCMI 共享内存头：
  - `Channel Status`：`Free`（bit 0）与 `Error`（bit 1）。
  - `Channel Flags`：轮询标志（bit 0）。
  - `Length`：包含 4 字节 Message Header 的消息长度。
  - 32 位 Message Header：Token `[7:0]`、MessageType `[10:8]`、ProtocolID `[19:11]`、MessageID `[31:20]`。
- 严格校验空指针、最小帧长、`Length >= 4`、`12 + Length <= mailbox capacity`，并按小端序复制载荷。
- `MailboxChannel` 使用互斥锁串行化发布；通道 `Free=0` 时返回 `Error::ChannelBusy`，阻止并发覆写和双取竞态。
- `Arbitrator` 维护受信任代理、OSPM、非特权客户代理三类角色，以及每代理协议白名单和设备/域访问矩阵。
- 内置协议 ID：Base `0x10`、Power `0x11`、Clock `0x14`、Sensor `0x15`、Reset `0x16`、Voltage `0x17`。
- 解码并执行 Base 权限命令：
  - `BASE_SET_DEVICE_PERMISSIONS = 0x09`，载荷为 `AgentID / DeviceID / Flags`。
  - `BASE_SET_PROTOCOL_PERMISSIONS = 0x0A`，载荷为 `AgentID / ProtocolID / Flags`。
  - `BASE_RESET_AGENT_CONFIGURATION = 0x0B`，载荷为 `AgentID / Flags`，`Flags bit0 = PERMISSIONS_RESET`。
- 注册并校验快速通道 MMIO 门铃地址的代理归属、协议/设备权限和撤销状态；权限撤销或代理配置重置会将对应门铃标记为悬空，后续访问返回 `DanglingAccess`。

## 目录结构

- `include/scmi/arbitrator.hpp`：公共 C++17 API、SCMI 常量、结果类型和仲裁器声明。
- `src/arbitrator.cpp`：小端解码、邮箱通道、权限矩阵、Base 命令处理和门铃注册表实现。
- `tests/test_arbitrator.cpp`：无第三方框架的单元/并发测试。
- `CMakeLists.txt`：构建静态库 `scmi_arbitrator` 和测试可执行文件，并注册 CTest。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel
ctest --test-dir build --output-on-failure
./build/scmi_arbitrator_tests
```

测试程序包含 157 项检查，覆盖：

- Message Header 位段编码/解码、长度不足、越界容量、错误状态位。
- 通道忙碌拒绝覆写、8 线程同时发布仅一个成功、释放后复用。
- 非特权代理提权、修改他方权限、越权重置被拒绝。
- OSPM 对非特权租户的合法授权边界，以及对 Trusted/OSPM 目标的限制。
- 三条 Base 权限命令的合法编码、错误标志、短载荷和线格式状态码。
- 门铃地址归属不匹配、未知地址、协议/设备撤销后的 `DanglingAccess`。
- 普通协议命令的协议白名单与首载荷设备/域矩阵隔离。

## 集成示例

```cpp
#include "scmi/arbitrator.hpp"

using namespace scmi::arbitration;

Arbitrator arbitrator;
arbitrator.registerAgent(AgentConfig{
    10, AgentRole::Unprivileged, true,
    {kBaseProtocolId, kClockProtocolId}, {100}});
arbitrator.registerDevice(DeviceDescriptor{100, kClockProtocolId, "clock0"});
arbitrator.registerFastChannel(
    FastChannelDescriptor{0x40001000ULL, 10, kClockProtocolId, 100});

MailboxChannel mailbox(256);
MailboxMessage message;
message.header = decodeMessageHeader(
    encodeMessageHeader(1, MessageType::Command, kClockProtocolId, 0x03));
message.payload.resize(sizeof(std::uint32_t));
writeLe32(message.payload.data(), 100);

mailbox.publish(message);
ParseResult parsed = mailbox.consume();

AgentRequest request{10, 0x40001000ULL, std::move(parsed.message)};
Decision decision = arbitrator.handle(request);
if (!decision.allowed) {
    // 根据 decision.error / decision.scmi_status 生成 SCMI 错误响应。
}
```

载荷中的小端整数通过公共函数 `writeLe32` 写入。

## 平台授权策略

| 调用方 | 设置设备/协议权限 | 重置代理配置 |
| --- | --- | --- |
| Trusted | 可管理任意代理 | 可重置任意代理 |
| OSPM | 仅可管理 `Unprivileged` 客户代理 | 可重置 `Unprivileged` 或自身 |
| Unprivileged | 一律拒绝，防止自行提权 | 一律拒绝（含 `OWN` 或自身目标） |

该策略是组件内置的多租户平台策略，可在 `Arbitrator` 的角色判定处按实际 SCP 部署调整。所有共享状态均由 `std::mutex` 保护；解析层只使用标准库容器和算法，不依赖第三方组件。
