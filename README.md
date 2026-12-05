# ESP32-C3/C6 WCL + PMS security arbitration library

纯 C++17、零外部依赖的硬件安全仲裁模型，供 RISC-V ESP32-C3/C6
固件仿真器集成。库覆盖三部分：

- `WorldController`：WCL 入口检查、`WORLD_PREPARE`/`WORLD_TRIGGER_ADDR`
  原子切态、13 级 `STATUSTABLE` 嵌套栈与一次性配置锁定。
- `PermissionManager`：IRAM0 三段、DRAM0 两段、Cache 映射 Flash 与外设
  区域的独立 World0/World1 `R/W/X` 权限、`PMS_LOCK` 和跨边界的整笔校验。
- `GdmaController`：GDMA 通道/外设世界归属、SRAM 区域掩码，以及描述符、
  源地址、目的地址的全量预检和总线故障中止。
- `SecurityArbiter`：把代码世界权限检查与 WCL 切态组合成一次事务式取指。

公开头文件位于 `include/esp_security/`，统一入口为
`#include "esp_security/esp_security.hpp"`。

## 构建与测试

```sh
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

库和测试都启用 `-Wall -Wextra -Wpedantic -Werror`。代码也通过了
`-Wconversion -Wsign-conversion -Wshadow` 的扩展告警检查。

## WCL 使用方式

```cpp
using namespace esp_security;

WorldController wcl(World::World1);
wcl.configureEntry(1, 0x40001000, true);   // WCL_CORE_0_ENTRY_1_ADDR
wcl.setTriggerAddress(0x42000000);         // WORLD_TRIGGER_ADDR
wcl.lockWorldUpdate();                     // WCL_CORE_0_WORLD_UPDATE

// 仿真器把取指地址所属的代码世界一并传入。
WclResult entered = wcl.fetch(0x40001000, World::World0);

// WORLD_0 返回 WORLD_1 前必须准备，并精确执行 trigger 地址。
wcl.prepare(World::World1);
WclResult exited = wcl.trigger(0x42000000);
```

关键语义：

- `WORLD_1 -> WORLD_0` 仅接受 `ENTRY_CHECK` 位有效且地址精确命中的入口；
  非入口取指返回 `WclFault::EntryCheckRejected`（`WclResult::isViolation()` 为
  `true`，即 `WCL_VIOLATION`），状态不变。
- `WORLD_0 -> WORLD_1` 必须先 `prepare()`；`trigger()` 同时校验准备目标、
  trigger 精确地址和栈顶前驱世界，全部通过后才原子更新世界与深度。
- `STATUSTABLE` 只读。每次进入按深度压入 `from_world`/`from_entry`，退出
  只恢复栈顶，禁止跨层伪造返回上下文。
- `lockWorldUpdate()` 后入口、使能位图和 trigger 地址不可再改，只有
  `coldReset()` 能清除锁定；运行时进入/返回仍可执行。

集成仿真器可直接使用事务式取指封装：

```cpp
SecurityArbiter arbiter(World::World1);
SecurityFetchResult fetched =
    arbiter.fetch(pc, instruction_owner_world, instruction_bytes);
if (!fetched.accepted) {
    if (fetched.pms.fault != PmsFault::None) {
        // 代码页权限拒绝
    } else {
        // WCL 入口/返回检查拒绝
    }
}
```

`fetch()` 先按 `instruction_owner_world` 校验 PMS `X` 权限，再调用 WCL；
权限失败时不会提交任何世界切换，避免“先切态、后拒绝”的半完成状态。

## PMS 使用方式

```cpp
PermissionManager pms;
pms.configureIram0(0x40000000, 0x00080000, 0x40040000, 0x40060000);
pms.configureDram0(0x3FC80000, 0x00040000, 0x3FCA0000);
pms.setPermissions(RegionId::Dram0Segment1, World::World1,
                   kPermReadWrite);
pms.lockPms();

PmsResult access = pms.checkAccess(World::World1, 0x3FCA1000, 4,
                                   AccessType::Read);
```

关键语义：

- 地址区间为半开区间 `[base, end)`；每个区间拥有独立的
  `PermissionMask[World0, World1]`。
- `SPLITADDR_0 > SPLITADDR_1`、越界分割或与其他空间重叠都拒绝配置。
- 多字节访问逐段校验。非对齐 4 字节访问跨过允许区/禁止区时，
  `crossed_boundary=true` 且返回 `PermissionDenied`，不产生部分访问。
- `lockPms()` 后，任何世界（包括 `WORLD_0`）的权限或分割修改都返回
  `PmsFault::Locked`，仅 `coldReset()` 恢复默认寄存器状态。
- 默认映射：IRAM0 `0x40000000`、DRAM0 `0x3FC80000`、Flash
  `0x42000000`、Peripheral `0x60000000`；默认 World0 为 `RWX`，
  World1 为无权限。

## GDMA 与外设使用方式

```cpp
GdmaController gdma(pms);
gdma.configureChannel(0, World::World1, kDram0Segment1Mask);

GdmaTransfer tx{descriptor, 0x20, source, destination, 0x20};
GdmaResult result = gdma.transfer(0, tx);
```

关键语义：

- 通道的 `world` 与 `sram_mask` 同时约束描述符、源和目的区间。PMS
  权限与通道掩码任一拒绝都返回 `GdmaFault::BusFault`。
- 校验顺序为 descriptor -> source -> destination。任一步失败即
  `aborted=true`，`completedTransfers()` 不增加，搬运保持原子性。
- `bindPeripheral()` 绑定外设世界和 SRAM 掩码。`peripheralAccess()`
  拒绝跨世界通道访问，并继续复用 PMS 权限检查。

## 测试覆盖

`tests/test_security.cpp` 是自包含测试程序，覆盖：

- 合法入口、禁用入口、非入口直接取指、未准备返回和错误 trigger 地址；
- 嵌套 WORLD0 中断的 `STATUSTABLE` 压栈、逆序恢复与 13 级溢出；
- WCL 配置锁和 PMS 锁在 World0 写入下的防篡改；
- 非法倒挂 SplitAddr、非对齐 4 字节跨分割整笔阻断；
- GDMA 描述符/源/目的跨世界越权、区域掩码越权和搬运中止。
