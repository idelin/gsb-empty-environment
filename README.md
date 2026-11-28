# ptp_bmca — 可嵌入 IEEE 1588-2019 BMCA 与边界时钟状态机

面向数据中心与 5G 承载网时间同步子系统的零外部依赖 C++17 库。它实现了
IEEE 1588-2019 §9.3.4 数据集比较算法与 §9.3.5 状态决策算法，并为多端口
边界时钟（Boundary Clock, BC）维护 `E_rbest`、`E_best`、`parentDS`、
`currentDS` 及每端口状态。

构建时启用 `-std=c++17 -Wall -Wextra -Wconversion -Werror`，无告警、无外部依赖。

## 目录结构

```
include/ptp/types.hpp               基础类型、端口状态、比较结果枚举
include/ptp/dataset_comparison.hpp  §9.3.4 Part 1 / Part 2 比较算法
include/ptp/bmca.hpp                多端口 BMCA、资格过滤、状态决策
include/ptp/ptp.hpp                 伞形头文件
src/dataset_comparison.cpp
src/bmca.cpp
tests/test_main.cpp                 零依赖断言测试（CTest 注册）
```

## 构建与测试

```sh
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

## 快速开始

库里不读取系统时钟：所有时间点由调用者以单调纳秒 `ptp::TimePointNs` 传入，
因此完全确定、可在仿真器中驱动。

```cpp
#include "ptp/ptp.hpp"

using namespace ptp;

DefaultDS d0{};
d0.clockIdentity = ClockIdentity::from_u64(0x00000000000000BCULL);
d0.clockQuality.clockClass = 248;   // 可成为从时钟的普通 BC
d0.numberPorts = 2;
d0.priority1 = 128;
d0.priority2 = 128;

BmcaConfig cfg{};
cfg.foreignMasterWindowNs  = 4'000'000'000ULL;
cfg.announceReceiptTimeoutNs = 3'000'000'000ULL;
cfg.foreignMasterThreshold = 2;

BoundaryClock bc(d0, {PortConfig{1}, PortConfig{2}}, cfg);
bc.initialize(0);

AnnounceDataset announce{};
announce.grandmasterPriority1 = 10;
announce.grandmasterClockQuality.clockClass = 6;
announce.grandmasterIdentity = ClockIdentity::from_u64(0x00000000000000AAULL);
announce.stepsRemoved = 0;
announce.senderPortIdentity = {
    ClockIdentity::from_u64(0x00000000000000AAULL), 1};

bc.receive_announce(1, announce, 0);
bc.receive_announce(1, announce, 1'000'000'000ULL); // 资格达成
const BmcaResult& r = bc.update(1'000'000'000ULL);

assert(bc.port_state(1) == PortState::SLAVE);
assert(bc.port_state(2) == PortState::MASTER);
assert(r.current.stepsRemoved == 1);                 // E_best.stepsRemoved + 1

auto out = bc.outgoing_announce(2);                  // 仅 MASTER 端口有外发
assert(out.has_value());
assert(out->stepsRemoved == 1);
```

## 数据集比较（§9.3.4）

`compare_datasets(a, b)` 依次执行：

**Part 1（数值越小越优）**

1. `grandmasterPriority1`
2. `grandmasterClockQuality.clockClass`
3. `grandmasterClockQuality.clockAccuracy`
4. `grandmasterClockQuality.offsetScaledLogVariance`
5. `grandmasterPriority2`
6. `grandmasterIdentity`

任一项不同即返回 `A_BETTER_THAN_B` / `B_BETTER_THAN_A`。

**Part 2（仅当 `grandmasterIdentity` 相同）**

1. `stepsRemoved`：相差大于 1 跳时，距离近者为普通更优（plain）。
2. 相差恰好 1 跳：识别“同一条 Announce 反向经过本机”的中继特例，并按拓扑裁决。
3. `stepsRemoved` 相同：依次比较发送者 `ClockIdentity`、发送者 `PortNumber`。
4. 发送者完全相同时：比较接收端口 `receiverPortIdentity`（先 ClockIdentity，再 PortNumber）。
5. 所有字段（含收发端口）都相同：返回 `ERROR`。

凡是由 Part 2 拓扑信息裁决的结果，均返回 `A_BETTER_BY_TOPOLOGY` /
`B_BETTER_BY_TOPOLOGY`；这使状态引擎能够把“同一 GM 的冗余路径”精确置为
`PASSIVE`，而不是误判成 `MASTER` 或第二个 `SLAVE`。

便捷函数：`dataset_a_is_better()`、`datasets_identical()`、
`compare_announce_datasets()`、`dataset_compare()`。

## 端口状态与状态决策

全部状态：`INITIALIZING`、`LISTENING`、`PRE_MASTER`、`MASTER`、`PASSIVE`、
`UNCALIBRATED`、`SLAVE`、`FAULTY`。

`run_state_decision()` 是无 I/O 的纯函数，`BoundaryClock` 内部调用它。
分支语义：

| 分支 | 条件 | 推荐端口状态 |
|------|------|--------------|
| `M1` | 本地 `D0` 胜出，`clockClass <= 127` | 全部 `MASTER` |
| `M2` | 本地 `D0` 胜出，`clockClass > 127` | 全部 `MASTER` |
| `M3` | 外部更优，但本地 `clockClass <= 127` 禁止成为 `SLAVE` | 全部 `MASTER` |
| `S1` | 外部更优，`clockClass > 127`，选出唯一 `SLAVE` | 一个 `SLAVE`，其余 `MASTER` |
| `P1` | 选出 `SLAVE`，且存在同 GM 冗余路径 | 一个 `SLAVE`，冗余口 `PASSIVE` |
| `P2` | 选出 `SLAVE`，且某端口面对 master-only 外部钟 | 一个 `SLAVE`，该口 `PASSIVE` |

关键规则：

- **`clockClass <= 127` 的本地时钟永远不能进入 `SLAVE`**，即使存在更优外部 GM，
  也走 `M3` 保持 `MASTER`。
- 任一时刻最多只有一个 `SLAVE`。
- 某端口 `E_rbest` 与 `E_best` 指向同一 `grandmasterIdentity`，且其
  `stepsRemoved <= E_best.stepsRemoved + 1` 时，该端口置 `PASSIVE`（冗余路径）；
  大于 1 跳则视为独立下游分支置 `MASTER`，从而形成无环生成树。
- `PRE_MASTER` 与 `UNCALIBRATED` 由 `BmcaConfig::allowPreMaster` /
  `requireCalibration` 启用；`FAULTY` 用于非法端口配置。

## 外源资格、过滤与超时

- `foreignMasterThreshold`（默认 2）：同一发送者在 `foreignMasterWindowNs`
  窗口内至少收到 2 条 `Announce` 才具备资格。
- 丢弃发送者 `ClockIdentity` 等于本机 `ClockIdentity` 的环回宣告。
- 丢弃 `grandmasterIdentity` 等于本机 `ClockIdentity` 的自身宣告回环。
- 丢弃 `stepsRemoved >= maxStepsRemoved`（默认 255）的宣告。
- `announceReceiptTimeoutNs` 内未刷新记录即视为失效；父时钟超时后自动
  在剩余端口中重新选出唯一 `SLAVE`，实现无环主从倒换。
- 时间参数为 0 时关闭对应老化（便于特殊场景）。

## 数据集中与外发 Announce

当唯一 `SLAVE` 端口切换或 `E_best` 变化时：

- `parentDS.parentPortIdentity = E_best.senderPortIdentity`
- `parentDS` 的 GM 字段来自 `E_best`
- `currentDS.stepsRemoved = E_best.stepsRemoved + 1`
- 所有处于 `MASTER` 的端口由 `outgoing_announce()` 生成更新后的外发
  `Announce`（GM 字段、`stepsRemoved`、`sourcePortIdentity`）。

若级联后 `stepsRemoved` 达到 `maxStepsRemoved`（255），该端口不再生成外发
Announce，避免传播非法拓扑距离。

访问接口：`parent_ds()`、`current_ds()`、`e_best()`、`e_rbest(port)`、
`last_result()`、`master_announces()`。

## 验收场景覆盖（tests/test_main.cpp）

- 同 GM 环路经 Part 2 识别，一路 `SLAVE`、一路 `PASSIVE`（含等距与相差 1 跳）。
- 三端口环网：同 GM 双路径 + 一条独立下游分支 → `SLAVE`/`PASSIVE`/`MASTER`。
- `clockClass <= 127`（6、127）强制拒绝 `SLAVE`；128 才允许成为 `SLAVE`。
- 资格窗口内 2 条才生效；窗口外第二条不生效。
- 环回发送者、自身 GM、`stepsRemoved = 255` 均被丢弃，254 可接收。
- Announce 接收超时后主从无环倒换，且始终只有一个 `SLAVE`。
- `stepsRemoved` 沿 BC 链级联递增 1 → 2 → 3，`parentDS` 同步更新。
- Part 1 六个字段顺序、Part 2 发送/接收端口决胜、`ERROR` 等精确结果。
- `PRE_MASTER`、`UNCALIBRATED` 状态与校准迁移、非法配置 `FAULTY`。

运行 `ctest` 时测试可执行文件会输出 `checks` 与 `failures` 计数。
