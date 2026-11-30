# SPC-4 Persistent Reservations

零外部依赖、可嵌入的 C++17 SCSI-3 SPC-4 Persistent Reservations
实现。每个 `spc4::PersistentReservations` 实例表示一个逻辑单元（LU），
保存该 LU 的 I_T Nexus 注册表、当前预留以及 32 位 `PRgeneration`。

## 文件与构建

- `include/persistent_reservations.hpp`：完整头文件实现，可直接嵌入。
- `include/spc4/persistent_reservations.hpp`、`include/scsi_persistent_reservations.hpp`：兼容转发头。
- `src/persistent_reservations.cpp`：静态库编译单元。
- `tests/test_persistent_reservations.cpp`：CTest 单元测试。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

库目标为 `persistent_reservations::persistent_reservations`。GCC/Clang
构建时对库和测试统一启用：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

## 基本用法

```cpp
#include "persistent_reservations.hpp"

using namespace spc4;

PersistentReservations lun;
const ITNexus host_a{0x100, 0x200};
const ITNexus host_b{0x101, 0x200};
const ReservationKey key_a = 0xA001;
const ReservationKey key_b = 0xB001;

lun.register_nexus(host_a, key_a);
lun.register_nexus(host_b, key_b);

// host_a 建立 All-Registrants 预留。
lun.reserve(host_a, key_a,
            ReservationType::ExclusiveAccessAllRegistrants);

// I/O fencing 检查。
if (lun.check_access(host_b, CommandClass::Write) == Status::Good) {
    // 允许写。
}

// 接管 host_a 的预留，并把 host_a 的全部注册精确移除。
auto takeover = lun.preempt(host_b, key_b, key_a);
```

`PrOutRequest`/`process()` 提供与 SCSI CDB 字段一一对应的底层接口：
`reservation_key`、`service_action_reservation_key`、`type` 和 `aptpl`。
也可以使用 `register_nexus`、`reserve`、`release`、`clear`、`preempt`、
`preempt_and_abort` 等类型安全便捷方法。

## 预留类型

| 枚举 | SPC-4 Type | 名称 |
| --- | ---: | --- |
| `WriteExclusive` | `01h` | Write Exclusive |
| `ExclusiveAccess` | `03h` | Exclusive Access |
| `WriteExclusiveRegistrantsOnly` | `05h` | Write Exclusive - Registrants Only |
| `ExclusiveAccessRegistrantsOnly` | `06h` | Exclusive Access - Registrants Only |
| `WriteExclusiveAllRegistrants` | `07h` | Write Exclusive - All Registrants |
| `ExclusiveAccessAllRegistrants` | `08h` | Exclusive Access - All Registrants |

`TEST UNIT READY` 和 `INQUIRY` 不受数据预留限制。其余命令的访问矩阵如下：

| 类型 | 持有者读 | 持有者写 | 其他注册者读 | 其他注册者写 | 未注册者读 | 未注册者写 |
| --- | --- | --- | --- | --- | --- | --- |
| Write Exclusive | 允许 | 允许 | 允许 | 冲突 | 允许 | 冲突 |
| Exclusive Access | 允许 | 允许 | 冲突 | 冲突 | 冲突 | 冲突 |
| Write Exclusive - RO | 允许 | 允许 | 允许 | 允许 | 允许 | 冲突 |
| Exclusive Access - RO | 允许 | 允许 | 允许 | 允许 | 冲突 | 冲突 |
| Write Exclusive - AR | 允许 | 允许 | 允许 | 允许 | 允许 | 冲突 |
| Exclusive Access - AR | 允许 | 允许 | 允许 | 允许 | 冲突 | 冲突 |

`WRITE` 与 `UNMAP` 使用相同的写权限判断。All-Registrants 预留没有单一
持有者，所有当前注册的 I_T Nexus 都是持有者。

## 状态与代次

- 注册表以 `ITNexus{initiator_port, target_port}` 为键，值为 64 位
  `ReservationKey`。
- 非 All-Registrants 预留记录唯一持有者 Nexus；All-Registrants 预留只记录类型
  和 `all_registrants` 标记。
- `PRgeneration` 只在 `REGISTER`、`REGISTER AND IGNORE EXISTING KEY`、
  `CLEAR`、`PREEMPT`、`PREEMPT AND ABORT` 真实改变注册表时递增。
- `RESERVE`、`RELEASE`、幂等 `REGISTER`、未命中目标的 `PREEMPT` 均不递增。
- All-Registrants 下，最后一名注册者注销会释放预留；仍有注册者时预留转移到
  剩余所有注册者。
- `CLEAR` 和实际移除注册的 `PREEMPT` 会为被移除且非请求方的 Nexus 排队
  `UnitAttention::ReservationsPreempted`。

`registrations()`、`reservation()`、`report()` 和 `generation()` 可读取
PR IN 所需状态；`take_unit_attention()` 与 `drain_unit_attentions()` 消费
待处理的 Unit Attention。

## APTPL 掉电恢复

APTPL 遵循 SPC-4 的“最后收到的有效 APTPL 位”规则。REGISTER 成功时会记录
请求中的 APTPL 值；其他动作忽略该位。显式切换可使用 `set_aptpl()`。

```cpp
// 注册并激活 APTPL。
lun.register_nexus(host_a, key_a, false, true);

// 掉电前保存非易失快照。
const std::string nvram = lun.snapshot();

// 重新上电：APTPL=1 时恢复注册、预留和 PRgeneration。
PersistentReservations rebooted =
    PersistentReservations::from_snapshot(nvram);

// 也可以原位重启；失败时返回 false 且原状态不变。
bool restored = lun.load_snapshot(nvram);
```

快照为带 magic、版本和 trailer 的不透明小端二进制格式，不依赖 JSON、
Boost 或文件系统。APTPL=0 的快照在上电恢复后会得到空注册表、无预留，
`PRgeneration` 从 0 开始；APTPL=1 时完整保留注册键、预留类型、持有者或
All-Registrants 标记以及 `PRgeneration`。

## 测试覆盖

单元测试覆盖：

- 6 种预留类型的持有者/注册者/未注册者读写及 `UNMAP`/`TUR`/`INQUIRY` 矩阵；
- `REGISTER` 的注册、改键、幂等、零键忽略、IGNORE EXISTING KEY；
- All-Registrants 最后注册者注销释放和任意注册者 RELEASE；
- `PREEMPT` 命中/未命中持有者、重复目标键、All-Registrants 零键抢占；
- `PREEMPT AND ABORT` 状态与 abort 标记；
- `CLEAR` 清理及 `RESERVATIONS_PREEMPTED` Unit Attention；
- `PRgeneration` 单调递增边界；
- APTPL=0 清空、APTPL=1 恢复、最后 APTPL 值和快照损坏拒绝。

实例本身不内置互斥锁；共享同一 LU 的多线程调用方应串行化
`process()`/`check_access()`。
