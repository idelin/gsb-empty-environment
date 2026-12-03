# afdx_guard — AFDX 虚拟链路安全核验库（C++17）

面向机载综合模块化航电（IMA）交换节点与 AFDX（ARINC 664 Part 7）端系统接收栈的**零外部依赖** C++17 核验库。库以帧描述符为输入，串联三道安全/确定性检查：

1. **VL ↔ 端口白名单**：校验目的虚拟链路标识与 UDP/访问端口映射，阻断未配置 VL、端口错配的跨网非法注入；并提供 AFDX 目的 MAC（32 bit 常数前缀 + 16 bit VL ID）解析/构造辅助。
2. **BAG 流量管制**：基于整数纳秒令牌桶的带宽分配间隔 policing，按 `(VL, 冗余网络)` 独立计量，限制超出突发深度的越界帧并支持额度恢复。
3. **双冗余序号去重与乱序窗口**：按 VL 维护 8 bit AFDX 序号（SN=0 复位、1..255 循环）的模 256 历史位图，识别 A/B 双网冗余副本与同网重传，接受窗口内前跳/迟到帧，拒绝窗口外序号。

任务原始需求：机载综合模块化航电交换节点在转发 AFDX（ARINC 664 Part 7）数据帧时，需要为端系统接收栈提供可嵌入的 C++17 虚拟链路安全核验库。该机制通过校验目的虚拟链路标识（VL）与端口映射白名单阻断跨网非法注入，结合带宽分配间隔（BAG）流量管制限制突发越界帧，并在双冗余网络间依据帧序号执行去重与乱序窗口判定。交付内容包含零外部依赖的 C++17 头文件与源码、构建配置及覆盖合法双网冗余与注入拦截的单元测试。

## 目录结构

```
include/afdx_guard/afdx_guard.hpp  公共 API（帧/判定/白名单/BAG/序号/门禁）
include/afdx_guard/clock.hpp       可选 monotonic 时钟辅助（核心不依赖）
src/afdx_guard.cpp                 全部实现
tests/test_afdx_guard.cpp         自带微型测试框架的单元测试（无第三方依赖）
examples/quickstart.cpp           端到端用法演示
CMakeLists.txt                     CMake 构建（静态库 + 测试 + 示例 + ctest）
Makefile                           无 CMake 时的便捷构建（make test / make demo）
```

## 构建与测试

要求支持 C++17 的编译器（已在 Apple clang 21 / arm64 与 GNU 兼容选项下验证）。

CMake 方式：

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/afdx_demo
```

Makefile 方式：

```bash
make test     # 构建并运行单元测试
make demo     # 构建并运行示例
make          # 同时构建测试、示例与静态库 build-make/libafdx_guard.a
```

可选的 sanitizer 验证：

```bash
clang++ -std=c++17 -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
  -Iinclude src/afdx_guard.cpp tests/test_afdx_guard.cpp \
  -o build-make/afdx_tests_san && ./build-make/afdx_tests_san
```

## 嵌入用法

```cpp
#include "afdx_guard/afdx_guard.hpp"
using namespace afdx_guard;

GateConfig config;
config.default_bag = BagPolicy{8, 2};          // 8 ms BAG，突发深度 2 帧
config.sequence.reorder_window = 2;            // 窗口 {+0,+1,+2}

VlSecurityGate gate(config);
gate.setBinding(1001, 4000);                  // VL 1001 -> UDP 端口 4000
gate.setBagPolicy(1001, BagPolicy{4, 2});     // 可选：按 VL 覆盖 BAG

Frame frame{};
frame.vl_id = extracted_vl_id;                // 可由 extractVlIdFromDestinationMac 得到
frame.dst_port = udp_destination_port;
frame.network = Network::A;                   // 或 Network::B
frame.sequence = afdx_sequence_suffix;        // 帧尾 CRC 前的 1 字节 SN
frame.timestamp_ns = monotonic_timestamp_ns;  // 调用方注入（硬件定时器/RTOS tick）

Verdict verdict = gate.inspect(frame);
if (verdict.accepted()) {
    deliver_to_application(frame);            // Deliver / DeliverReordered
} else if (verdict.duplicate()) {
    /* 合法 A/B 冗余副本或同网重传，静默丢弃 */
} else {
    log_security_event(verdict.reason);       // 白名单/BAG/序号违规
}
```

也可以单独使用各阶段组件（`Whitelist`、`BagPolicer`/`BagRegistry`、`VlSequenceTracker`/`SequenceRegistry`）组合自有流水线；`VlSecurityGate` 是它们的聚合门面并维护 `Statistics` 计数。

## 判定语义

| 阶段 | 触发条件 | `Reason` | `Disposition` | 接收栈动作 |
| --- | --- | --- | --- | --- |
| 描述符 | 网络标识非法 / 时间戳为负 | `InvalidFrame` | `Drop` | 丢弃并计数 |
| 白名单 | VL 未配置 | `VlNotConfigured` | `Drop` | 注入拦截，安全事件 |
| 白名单 | VL 绑定端口与目的端口不一致 | `PortMismatch` | `Drop` | 注入拦截，安全事件 |
| BAG | 令牌桶无足额信用（突发越界） | `BagExceeded` | `Drop` | 管制丢弃 |
| 序号 | SN 前跳/后落后于窗口 | `SequenceWindow` | `Drop` | 丢弃并计数 |
| 序号 | 相同 `(VL,SN)` 来自另一冗余网 | `DuplicateRedundant` | `SuppressDuplicate` | 去重抑制 |
| 序号 | 相同 `(VL,SN)` 来自同一网络 | `DuplicateRetransmit` | `SuppressDuplicate` | 去重抑制 |
| 序号 | SN=0 复位标记 | `SequenceReset` | `Deliver`（`sequence_reset=true`） | 重建序号纪元 |
| 序号 | 窗口内前跳或迟到补齐 | `Ok`（`reordered=true`） | `DeliverReordered` | 交付 |
| 序号 | 首个 / 严格顺序帧 | `Ok` | `Deliver` | 交付 |

## 标准约定映射

- **目的 MAC / VL**：48 bit 目的地址 = 32 bit 集成商常数域 + 16 bit VL 标识；首字节低两位为组播/本地管理位（默认前缀 `03:00:00:00`，VL 位于第 4、5 字节大端）。前缀可通过 `MacAddressLayout` 配置。
- **BAG**：ARINC 664 定义典型 BAG 为 1 ms–128 ms 的 2 的幂；库不强制取值，`bag_ms` 与 `burst_frames` 均可配置，信用按真实纳秒时间整数累加，无浮点、无溢出风险（策略值经归一化）。
- **冗余序号**：AFDX 每 VL 每帧携带 1 字节序号后缀（位于 payload 末尾、MAC CRC 之前），双网 A/B 发送相同 SN；0 表示复位，正常序列 1–255 循环。库默认窗口 2，对应“首有效即交付 + 检查 `{+0,+1,+2}`”的经典冗余管理策略。

## 测试覆盖

`tests/test_afdx_guard.cpp` 共 16 个用例、逾百项断言：

- MAC VL 编解码往返、自定义前缀与空指针安全；
- 白名单增删/冲突/幂等/向量构造与三类判定；
- BAG 严格间隔、突发深度限制、额度恢复、`reset`、按网络/VL 隔离；
- 双网 A/B 合法冗余去重、同网重传识别、窗口内前跳与迟到补齐、窗口外拒绝、255→1 回绕、SN=0 复位纪元、多 VL 隔离；
- 端到端 `VlSecurityGate`：5 帧 × A/B 合法双网流（5 交付 + 5 冗余抑制 + 零拒绝）；
- 注入拦截三连：未知 VL、端口错配、伪造 MAC VL；且拒绝不污染序号状态；
- BAG 突发拦截与 10 ms 后恢复、配置突发深度放行；
- 序号窗口拒绝不污染水位、统计计数与 `resetStatistics`/`resetRuntime`、非法描述符、时钟辅助。

## 设计约束

- 仅使用 C++17 标准库（`<cstdint>`/`<array>`/`<vector>` 等），无第三方依赖、无网络/文件系统调用；核心不获取系统时间，时间戳由调用方注入，便于移植到 RTOS/裸机与硬件定时器。
- 运行时状态以小规模 `std::vector` 表 + 线性查找组织（配置 VL 数量有限），避免 `std::map`/哈希的不确定性；公开头文件不暴露实现细节。
- 库对象设计为单接收任务使用；多线程访问需由调用方在接收任务边界加锁。
- 构建开启 `-Wall -Wextra -Wpedantic` 零警告，并通过 AddressSanitizer + UndefinedBehaviorSanitizer 运行测试。
