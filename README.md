# MPLS RSVP-TE 带宽预留、抢占与 Facility FRR 库

零外部依赖、头文件式 C++17 控制面模型，覆盖 RFC 3209 RSVP-TE 与 RFC 4090
Facility Backup 的三个关键耦合点：

- 8 级 Setup/Holding Priority 带宽预留与联动扣减；
- SE（Shared Explicit）Make-Before-Break 共享带宽去重；
- Facility Bypass FRR 的 Merge Point 标签栈编译、双层标签转发与状态回收。

库只依赖 C++17 标准库，主入口为 `include/mpls/rsvp_te.hpp`。

## 构建与验收

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
./build/rsvp_te_demo
```

CMake 目标 `mpls::rsvp_te` 是 INTERFACE 库，并固定使用：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

也可以直接嵌入：

```cmake
target_link_libraries(your_target PRIVATE mpls::rsvp_te)
```

## 快速开始

```cpp
#include "mpls/rsvp_te.hpp"

using namespace mpls::rsvp;

RsvpTeEngine engine;
const NodeId ingress{1};
const NodeId egress{4};

const LinkId protectedLink =
    engine.topology().addLink(ingress, NodeId{2}, 1000);
engine.topology().addLink(NodeId{2}, NodeId{3}, 1000);
engine.topology().addLink(NodeId{3}, egress, 1000);

// 绕过 (1,2) 的备用路径：1 -> 5 -> 3
engine.topology().addLink(ingress, NodeId{5}, 1000);
engine.topology().addLink(NodeId{5}, NodeId{3}, 1000);

PathMessage path;
path.session = Session{100, 0x0A000001, ingress, egress};
path.lspId = 1;
path.bandwidth = 100;
path.attributes.setupPriority = 1;
path.attributes.holdingPriority = 1;
path.attributes.style = PathStyle::SharedExplicit;
path.attributes.localProtectionDesired = true;

const EstablishResult established = engine.establish(path);
if (!established.success) {
    return 1;
}

const BypassResult bypass =
    engine.installFacilityBypass(established.lsp, protectedLink,
                                 ProtectionType::Link);

PacketSimulator simulator(engine);
if (!simulator.start(established.lsp)) {
    return 1;
}
simulator.failLink(protectedLink);
const bool delivered = simulator.run();
```

未提供 ERO 时按链路 metric 做最短路；提供 ERO 时支持严格/松散节点和严格/松散
链路：

```cpp
path.ero = {
    EroHop::strictNode(NodeId{2}),
    EroHop::strictLink(link23),
    EroHop::looseNode(egress)
};
```

## 核心语义

### 1. 8 级带宽数组

`Link::availableBandwidth()` 返回 `std::array<Bandwidth, 8>`，下标就是 RSVP
priority（`0` 最高，`7` 最低）。Holding priority 为 `H` 的预留会在所有
`P >= H` 的级别可见：

```text
used[P]      = sum(reservation where holdingPriority <= P)
available[P] = capacity - used[P]
```

因此始终满足：

```text
available[0] >= available[1] >= ... >= available[7]
```

高优先级请求看到的可用带宽包含“可被抢占的低优先级带宽”。新增 Holding
Priority `H` 的预留只联动扣减 `H..7`，不会错误扣减更高优先级级别。每次预留、
抢占和拆除后都会重算缓存数组；`Topology::bandwidthInvariantsHold()` 可做断言。

### 2. SE Make-Before-Break 去重

同一 `Session` 的 SE LSP 在同一链路上不求和，而按 Tunnel 的聚合项计费：

```text
link reservation(tunnel) = max(active SE LSP bandwidths)
```

建立新 LSP ID 时只新增：

```text
delta = max(old_bw, new_bw) - old_bw
```

因此重叠链路上不会双扣。旧 LSP 删除时重新计算剩余 LSP 的最大值，只归还真实
差额：

```text
release = old_aggregate - max(remaining SE LSP bandwidths)
```

例如旧路径 `80`、新路径 `60` 共享一条链路，旧 LSP 拆除时该链路只归还 `20`，
而不是 `80`。FF（Fixed Filter）则在同 Tunnel 内独立求和，每条 LSP 删除时归还
自身全部带宽。两种行为都有独立测试。

### 3. 抢占与最小受害者集

新 LSP 只有满足以下条件才可抢占某个存量 LSP：

```text
victim.holdingPriority > new.setupPriority
```

即只能抢占严格更低优先级的 LSP；同优先级和高优先级均不可抢占。资源不足时，
引擎在所有待建立路径链路上联合选择受害者，而不是逐链路各自删除，因此不会因为
局部选择导致全局不可行。

选择目标按顺序比较：

1. 从 Priority `0` 到 `7` 逐级最小化受害者带宽，优先牺牲最低优先级；
2. 最小化所有路径链路上的超额释放；
3. 最小化受害者数量；
4. 使用确定性的 `LspKey` 排序消除歧义。

最多 18 个候选时使用完备子集搜索，得到上述目标下的最小集合；更多候选时使用
按优先级和带宽排序的贪心加剪枝回退。每个受害者都会生成：

- `PathTearMessage`（下游拆除）；
- `ResvErrorMessage{Preempted}`（上游错误）；
- `PreemptionEvent` 及对应 `ControlEvent`。

### 4. Facility Bypass FRR

`installFacilityBypass(lsp, protectedLink, ProtectionType::Link/Node)`
自动计算 PLR 到 MP 的备用路径：

- Link 保护：避开受保护链路；MP 是受保护链路下一跳之后的下游节点（末跳时为
  下一跳/egress）；
- Node 保护：同时避开受保护节点；MP 必须位于被保护节点之后。

Bypass 路径也按受保护 LSP 的带宽和 holding priority 预留；容量不足时安装失败，
不会留下部分状态。

PLR 使用受保护 LSP 的本地入标签作为查找键，编译两类 LFIB：

```text
正常:  inLabel -> Swap(outLabel), out protectedLink
FRR :  inLabel -> Push(bypassOuter), Swap(mpInner), out firstBypassLink
```

其中：

- `bypassOuter` 是 Bypass 隧道在第一个备用下一跳上的入标签；
- `mpInner` 是 Merge Point 在受保护 LSP 中期望收到的下游标签，不是 PLR
  原下一跳标签；
- 栈形如 `[bypassOuter, mpInner]`，MP 先弹出外层 Bypass 标签，再按内层标签
  继续正常转发。

`PacketSimulator` 支持普通转发、链路故障、节点故障和逐跳 trace。故障时可在 PLR
观察到两层标签栈，并在 MP 验证外层弹出后内层继续转发。

### 5. 软状态和拆卸

- `establish()` 同时启动 Path 与 Resv 软状态计时器；
- `refreshPath()`/`refreshResv()` 独立刷新各自截止时间；
- `advanceTime(deltaMs)` 在任一计时器过期时删除 LSP；
- `tearDownPath()`/`tearDownResv()` 立即拆除；
- 拆除会释放正常 LSP 预留、Bypass 预留、正常/FRR LFIB 表项和标签；
- SE 旧 LSP 拆除只释放差额；FF 释放独立预留。

默认 refresh 为 30 s，超时为 3 x refresh；可通过 `PathMessage` /
`ResvMessage` 字段覆盖。时间使用调用方驱动的逻辑毫秒，不依赖系统时钟，便于确定性
测试与仿真。

## 主要 API

| 类型/方法 | 作用 |
|---|---|
| `Topology::addLink` | 添加有向链路及容量/metric |
| `Topology::shortestPath` | 避链路/避节点/最小可用带宽路由 |
| `RsvpTeEngine::establish` | 处理 Path，完成准入、抢占、Resv 标签和 LFIB |
| `refreshPath` / `refreshResv` | 独立刷新软状态 |
| `advanceTime` | 推进逻辑时间并回收超时 LSP |
| `tearDownPath` / `tearDownResv` | 显式拆除 |
| `installFacilityBypass` | 编译链路/节点 Facility Bypass 与 FRR LFIB |
| `installNodeProtection` | 按受保护节点自动定位 PLR/MP |
| `lsp` / `activeLsps` | 查询 LSP、标签、ERO 路径、Bypass |
| `fibEntries` / `normalFibEntries` / `bypassFibEntries` | 检查全部、正常和 Bypass LFIB |
| `frrEntries` | 检查 PLR FRR 表项 |
| `PacketSimulator` | 端到端标签转发与故障切换 trace |
| `consistencyCheck` | 校验带宽、预留、标签和 FIB 一致性 |

## 验收测试

`tests/rsvp_te_tests.cpp` 覆盖：

- SE 共享链路 MBB 不双扣，旧 LSP 拆除只归还差额；
- FF 独立计费与拆除全额归还；
- 8 级 available 数组单调联动；
- 严格按 `holding > setup` 抢占；
- 最低优先级优先、同级最小超额释放；
- PathTear/ResvErr 事件；
- ERO、软状态刷新与超时回收；
- Facility Bypass 自动选路、MP 确定、正常 Swap 与 FRR 两层标签栈；
- 链路/节点故障端到端转发；
- PathTear 和软状态超时后带宽、Bypass、LFIB 全量回收。

## 目录

```text
include/mpls/rsvp_te.hpp   完整头文件库
tests/rsvp_te_tests.cpp    验收集
examples/demo.cpp          FRR 最小示例
CMakeLists.txt             零告警构建与 CTest
```

## 边界说明

- 这是控制面/转发面语义模型，不包含 RSVP/IP 线缆编码、定时器线程和内核 FIB
  编程；时间由 `advanceTime()` 驱动。
- 同一 Tunnel 的 SE LSP 必须使用相同 holding priority；风格冲突或优先级冲突会
  被拒绝。
- Bypass 带宽独立计费；当前不为 Bypass 安装额外抢占，容量不足时返回
  `BandwidthUnavailable`。
- 路由 metric 为无符号整数，带宽单位由调用方统一约定（通常 kbps）。
