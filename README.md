# PIC32MZ SBA 隔离库

纯 C++17 标准库实现的 PIC32MZ 系统总线仲裁器（SBA）权限隔离模型，可嵌入总线仿真、互连仲裁器或固件校验层。库不依赖 Microchip 头文件、第三方测试框架或动态容器来保存核心配置；`CfgPg` 与 `SbaTarget` 均为固定大小对象。

## 目录

- `include/pic32mz/sba.hpp`：公共类型、寄存器编解码与仲裁器接口。
- `src/sba.cpp`：配置校验、小端寄存器映像、原子裁决、锁与首错日志实现。
- `tests/test_sba.cpp`：无外部依赖的单元测试。
- `CMakeLists.txt`：静态库与 CTest 目标。
- `build.sh`：配置、构建并运行测试的一键脚本。

## 构建与测试

```bash
./build.sh
```

也可以使用标准 CMake 流程：

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
./build/sba_unit_tests
```

在当前 macOS 环境中，`build.sh` 会优先使用 Command Line Tools 下的 `ar`/`ranlib`，避免 `/usr/bin/ar` 的 `xcode-select` 垫片问题。Linux 或其他平台使用系统默认工具链。

## 寄存器模型

每个 `SbaTarget` 保存一个 128 字节、按小端序写入的 32 位寄存器映像，并提供 `readRegister32(RegisterId)` 与 `writeRegister32(RegisterId, value)`。

| 寄存器 | 模型字段 |
| --- | --- |
| `SBTxREGy` | `BASE[31:9]`、区域 `LOCK`（模型位 4）、`SIZE[3:0]`（位 3:0） |
| `SBTxRDy` | 低 4 位中 bit `g` 表示允许 `PGg` 读 |
| `SBTxWRy` | 低 4 位中 bit `g` 表示允许 `PGg` 写 |
| `CFGPG` | 256 个 8 位主控 ID 到 `PG0..PG3` 的真实分组表 |
| `CFGCON` | `PGLOCK` 位于 bit 11 |
| `SBTxELOG1` | `MULTI` bit31、`INITID[7:0]` bits15:8、`CODE[3:0]` |
| `SBTxELOG2` | 首次违例的 32 位地址 |
| `SBTxECON` | 原始控制字；模型保留 `ERRP` bit24 |
| `SBTxECLRS` / `SBTxECLRM` | 单错/多错清除入口 |

`SIZE=0` 按任务定义表示区域禁用。非零码按题设公式解码：

```text
size_bytes = 2^(SIZE + 9)
```

因此码值 0 的公式基量为 512 字节；在本模型中码值 0 同时是禁用编码，启用区域使用非零码。例如 `SIZE=3` 得到 `2^12 = 4096` 字节。所有多字节寄存器均通过 `loadLittleEndian32` / `storeLittleEndian32` 编解码。

## 硬件不变量

- `Region 0` 是全目标兜底背景区；`Region 1..7` 是前景区。
- 装载前景区时，整表先校验再提交：
  - 启用区域的 `BASE` 必须按解码后的 `SIZE` 自然对齐；
  - `BASE + SIZE` 不得发生 32 位回绕；
  - 任意两个启用前景区的半开区间 `[base, base + size)` 不得重叠；
  - 掩码只能使用低 4 位。
- 事务的真实权限组只由 `Transaction.initiator_id` 查 `CfgPg` 得到；`Transaction.self_reported_group` 仅用于仿真负例，裁决时完全忽略。
- 突发区间 `[address, address + length)` 必须完整位于同一个裁决区域：
  - 起点在前景区但右端越过该区边界，拒绝；
  - 起点在背景区但区间与任一前景区相交，拒绝；
  - 跨越两个前景区同样拒绝；
  - 区域对应的 `RD`/`WR` 掩码未授予真实 `PG` 时拒绝。
- 裁决结果是单一 `Verdict`，不存在逐字节放行。总线仿真器只有在 `Verdict.allowed == true` 后才能驱动整个突发；测试中的内存镜像会验证被拒绝的写突发不产生任何字节修改。
- `CFGCON.PGLOCK=1` 后，`CfgPg` 的映射写入和 `CFGPG` 字写入均返回 `Status::Locked`，且不能通过写 `CFGCON` 清零；只有 `CfgPg::reset()` / `SbaArbiter::reset()` 恢复。
- 区域 `LOCK` 置位后，该区域的 `BASE`、`SIZE`、`RD`、`WR` 均冻结；直接写 `SBTxREGy`、`SBTxRDy`、`SBTxWRy` 或调用配置接口都会被拒绝，只有目标复位恢复。
- 首次违例锁存主控 ID、地址、故障码、访问类型和区域号。故障未清除时，后续违例不覆盖首错，只置位 `ELOG1.MULTI` 并增加计数。调用 `clearMultipleError()`、写 `SBTxECLRM` 或 `clearFault()` 后才能重新锁存新的首错。

## 集成示例

```cpp
#include "pic32mz/sba.hpp"

using namespace pic32mz::sba;

int main() {
    SbaArbiter arbiter(1);
    CfgPg& cfgpg = arbiter.cfgpg();

    // DMA 主控 ID 0x05 被固件配置到真实权限组 PG2。
    if (cfgpg.mapInitiator(0x05, Group::Group2) != Status::Ok) {
        return 1;
    }

    RegionSet regions{};
    regions[0].read_groups = 0x01;   // 背景区只允许 PG0 读
    regions[0].write_groups = 0x01;
    regions[1] = makeRegionConfig(
        0x10000000u,
        /* SIZE = 3 -> 4 KiB */ 3,
        /* RD: PG2/PG3 */ 0x0C,
        /* WR: PG2  */ 0x04);

    if (arbiter.loadRegions(0, regions) != Status::Ok) {
        return 1;  // 对齐、回绕或重叠校验失败，原配置保持不变
    }

    Transaction dma_write{
        0x05,              // 真实主控 ID，不是主控自报权限组
        0x10000010u,      // 突发起始地址
        64,               // 突发长度
        AccessKind::Write};

    Verdict verdict = arbiter.check(0, dma_write);
    if (!verdict.allowed) {
        const FaultRecord& fault = arbiter.target(0).firstFault();
        (void)fault;  // ELOG1/ELOG2 已锁存首错和 MULTI 状态
        return 2;     // 仲裁器必须原子中止整笔 DMA 突发
    }

    // 仅在此处驱动完整的 64 字节写事务。
    arbiter.cfgpg().lockPg();
    return 0;
}
```

也可以不使用 `SbaArbiter`，直接组合固定大小的 `CfgPg` 与 `SbaTarget`，便于接入现有互连模型或固件寄存器校验流程。

## 测试覆盖

`tests/test_sba.cpp` 覆盖：

- 小端编解码与 `SBTxREGy/RDy/WRy/ELOG` 字节映像；
- `CFGPG` 真实分组映射，以及忽略事务自报组；
- 前景区域重叠、非自然对齐、32 位回绕和掩码保留位拒绝；
- 前景区内部放行、背景回落、跨前景/背景和跨两个前景区的原子拦截；
- 读写掩码分离、越权写无部分写入；
- `PGLOCK` 冻结 `CFGPG`、区域 `LOCK` 冻结配置且仅复位恢复；
- 首次违例 ID/地址锁存、重复违例置 `MULTI` 且不覆盖首错、清除后重新锁存；
- 多目标路由、无效目标和目标间故障隔离。

该测试不依赖 GoogleTest 或 Catch2，直接由 `ctest` 运行；测试二进制返回非零即表示失败。
