# PIM-SM C++17 状态机与转发表合成库

零外部依赖、可嵌入的 IPv4 PIM-SM 控制面库。它不绑定 socket、线程或定时器实现：
调用方提供单播路由表、RP 映射、PIM 消息和虚拟/单调时钟，库输出控制动作并合成
组播 FIB。随仓库提供确定性多路由器拓扑测试，验证 SPT 切换、剪枝传播、Assert
唯一转发者、上游链路切换和 RP 映射重建。

## 能力范围

- 最长前缀单播路由查询，并同时校验 RPF 入接口与 RPF 邻居，拒绝接口或邻居不匹配的组播包。
- 维护三套下游 Join/Prune 状态：
  - `(*,G)` 共享树下游接口；
  - `(S,G)` 源树下游接口；
  - `(S,G,rpt)` 剪枝接口及向 RP 方向传播的剪枝状态。
- Join/Prune 保持时间、周期刷新和超时删除；本地接收者可作为永久下游成员。
- 共享树到源树的无损切换：先沿 `(*,G)` 转发，直到收到通过严格 `(S,G)` RPF
  校验的数据；随后原子切换到 `(S,G)` FIB，并自动向 RP 方向发送
  `(S,G,rpt)` Prune。
- 多接入网段 PIM Assert 竞选，按 RFC 7761 顺序比较 RPT 位、协议优先级、
  路由度量，最后以更高路由器 IP 破平；落选接口从对应 FIB OIL 中排除。
- RP 映射按组前缀最长匹配、同长度优先级选择；RP 变化后重建共享树和
  `(S,G,rpt)` 上游方向。
- 简化的 Register / Register-Stop 控制，使源首跳路由器到 RP 的初始流量
  可在测试拓扑中完整闭环。
- 所有协议输出进入 `drain_actions()`，可由嵌入式传输层、测试网络或真实
  PIM 编解码层发送。

## 构建与测试

```bash
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

测试目标：

- `pim_unit_test`：RPF 最长前缀与严格邻居/接口、Assert 四级比较、IP 破平、
  Join/Prune 超时和刷新。
- `pim_topology_test`：6 台 PIM 路由器、3 个接收分支和一个三路由器
  多接入网段；覆盖 8 轮收敛预热、20 包稳态计数、R3↔R4 上游链路故障后
  RPF 迁移与 Assert 转发者从 R3 迁移到 R6，以及 RP 从 R2 切换到 R1 后的
  树重建和再次流量验证。

## 嵌入示例

```cpp
#include "pimsm/pim_sm.hpp"

using namespace pimsm;

TimerProfile timers;
RouterConfig config{"edge-router", make_ipv4(10, 255, 0, 1), 0, timers};
PimRouter router(config);

router.add_interface(InterfaceConfig{1, "eth0", make_ipv4(10, 0, 0, 1), 24});
router.add_interface(InterfaceConfig{2, "eth1", make_ipv4(10, 1, 0, 1), 24});

router.replace_routes({
    UnicastRoute{make_ipv4(10, 0, 0, 0), 24, 0, 1, 0, 0, "connected"},
    UnicastRoute{make_ipv4(10, 255, 0, 2), 32, make_ipv4(10, 1, 0, 2), 2, 100, 1}
});

router.set_rp_mappings({
    RpMapping{make_ipv4(239, 1, 1, 0), 24, make_ipv4(10, 255, 0, 2), 0}
});
router.add_local_receiver(1, make_ipv4(239, 1, 1, 1));

// Send all generated Join/Prune, Assert, Register actions through the transport.
std::vector<ControlAction> actions = router.drain_actions();

// Deliver a received PIM message with ingress interface and source IP filled in.
PimMessage message = ...;
router.receive_pim(message, now_ms);

// Feed a data packet arriving from the data plane.
DataPacket packet{group, source, sequence, ingress_interface, ingress_neighbor, 64};
DataForwardResult forward = router.receive_data(packet, now_ms);

// Periodic clock call drives refreshes and timer expiry.
router.tick(now_ms);

// Inspect synthesized (*,G)/(S,G) outgoing interface lists.
std::vector<FibEntryView> fib = router.fib();
```

当前库提供结构化 PIM 消息模型而不包含线路字节编解码和 UDP/IP socket；
这使状态机可以直接嵌入现有路由进程、协议栈或确定性验证环境。

## 目录

- `include/pimsm/pim_sm.hpp`：公共类型与 `PimRouter` API。
- `src/pim_sm.cpp`：RPF、状态机、Assert、计时器和 FIB 合成实现。
- `tests/pim_unit_test.cpp`：无外部框架的单元检查。
- `tests/pim_topology_test.cpp`：多分支拓扑、链路切换和 RP 变更端到端检查。
- `CMakeLists.txt`：静态库与 CTest 目标。
