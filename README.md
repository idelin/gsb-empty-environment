# XRDC 硬件隔离仲裁库

面向车规多核异构网关仿真宿主的可嵌入 C++17 库，使用标准库实现 NXP S32G XRDC（Extended Resource Domain Controller）的主域分配、内存区域描述符和外设访问控制槽模型。库不访问真实 MMIO，也不依赖操作系统；宿主负责把寄存器值转换为本库的配置对象，并在需要时通过返回码上报总线错误或隔离违规。

## 能力范围

- MDA：解析 DID[3:0]、PA、SA[1:0]，并支持编码回写。
- MRGD：维护每个域的读/写/执行权限掩码、有效位和 4 KiB 对齐的地址区间。
- PDAC：维护每个域的访问权限、槽有效位、信号量门控和当前属主域。
- 锁状态机：GVLD 全局使能、LK1 软锁、LK2 不可逆硬锁；非法锁寄存器写入原样拒绝。
- 内存裁决：合并所有命中 MRGD 的权限，只有请求区间被授权区间连续覆盖时才放行。
- 外设裁决：先校验 PDAC 域掩码，再校验信号量属主，阻止跨域抢占和未持锁访问。
- 失败即拒绝：越界、未对齐描述符、未映射、权限不足、跨域访问和锁后写入均返回明确状态码。

## 文件布局

```text
include/xrdc/xrdc.hpp   公共 API
src/xrdc.cpp            实现
tests/xrdc_tests.cpp    标准库单元测试
CMakeLists.txt          静态库、测试和安装规则
```

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

库只要求 C++17 标准库。也可关闭测试：

```sh
cmake -S . -B build -DBUILD_TESTING=OFF
```

## 快速使用

```cpp
#include "xrdc/xrdc.hpp"

#include <cstdint>

int main() {
    xrdc::XrdcController controller;

    xrdc::MasterDomainAssignment assignment;
    assignment.did = 2;
    assignment.privileged = true;
    assignment.security = xrdc::SecurityAttribute::ForceSecure;
    if (!xrdc::status_ok(controller.configure_master(9, assignment))) {
        return 1;
    }

    xrdc::MemoryRegion region;
    region.start = 0x40000000U;
    region.end = 0x40002000U; // 半开区间 [start, end)
    region.valid = true;
    region.permissions[2] = xrdc::kAccessReadWrite;
    if (!xrdc::status_ok(controller.add_region(0, region))) {
        return 1;
    }

    xrdc::PdacSlot peripheral;
    peripheral.valid = true;
    peripheral.semaphore_required = true;
    peripheral.permissions[2] = xrdc::kAccessReadWrite;
    if (!xrdc::status_ok(controller.add_peripheral(3, peripheral))) {
        return 1;
    }

    controller.set_gvld(true);
    if (!controller.acquire_peripheral(9, 3).allowed()) {
        return 1;
    }
    if (!controller.arbitrate_memory(
            9, 0x40000000U, 0x1000U, xrdc::AccessType::Write).allowed()) {
        return 1;
    }

    controller.raise_lk1();
    controller.raise_lk2();
    return 0;
}
```

## 寄存器模型

### MDA

本库采用固定的可移植位布局，未定义位在读解析时忽略：

| 字段 | 位 | 含义 |
| --- | --- | --- |
| DID | [3:0] | 域标识，范围 0..15 |
| PA | [4] | 特权属性 |
| SA | [6:5] | 安全属性 |

SA 编码为 `0=ForceSecure`、`1=ForceNonSecure`、`2=MasterSecure`、`3=MasterSecure1`。`decode_mda()` 用于解析原始 32 位寄存器值，`encode_mda()` 用于生成回写值；`validate_mda()` 拒绝越界 DID 和非法 SA。

### MRGD

`MemoryRegion` 表示已解析的 MRGD 语义：

| 字段 | 语义 |
| --- | --- |
| `start` | 起始地址，包含 |
| `end` | 结束地址，不包含 |
| `permissions[16]` | 每个域的 RWX 掩码，支持 16 个域 |
| `valid` | 描述符有效位 |

`start` 和 `end` 必须是 4096 的整数倍，且 `start < end`。对齐在配置阶段强制校验，未对齐描述符不会进入裁决表，从而阻断利用未对齐区间覆盖额外字节的绕过路径。权限位为 `Read=0x1`、`Write=0x2`、`Execute=0x4`，任何超出 `0x7` 的位都会被拒绝。

### PDAC

`PdacSlot` 表示一个外设访问控制槽：

| 字段 | 语义 |
| --- | --- |
| `permissions[16]` | 每个域允许的访问类型 |
| `valid` | 槽有效位 |
| `semaphore_required` | 是否要求先取得该槽的信号量 |

控制器还维护运行时的信号量属主。`acquire_peripheral()` 只在域拥有 PDAC 权限且槽未被其他域持有时成功；同一域重复获取是幂等的；其他域获取返回 `SemaphoreBusy`。`release_peripheral()` 只允许属主域释放。

## 锁状态机

锁寄存器使用低三位：

| 位 | 名称 | 语义 |
| --- | --- | --- |
| 0 | GVLD | 锁止逻辑全局使能 |
| 1 | LK1 | 一级软锁，可清除 |
| 2 | LK2 | 二级硬锁，置位后不可逆 |

规则如下：

- 未置 GVLD 时不能置 LK1/LK2，返回 `LockNotEnabled`。
- GVLD 单独置位只使能锁逻辑，不阻止配置写入。
- GVLD+LK1 期间所有 MDA/MRGD/PDAC 配置写入返回 `SecurityConfigurationLocked`；清除 LK1 后恢复写入。
- LK2 必须建立在 GVLD 之上。一旦 LK2 置位：
  - 所有锁寄存器写入若改变当前状态，返回 `IrreversibleLock`；
  - 清除 LK1、清除 LK2、撤销 GVLD 均被拒绝；
  - 修改 MDA 域映射、加宽 MRGD 地址区间、增删 MRGD/PDAC 均被拒绝；
  - 已有配置保持不变，裁决继续使用冻结的配置。
- 锁寄存器出现保留位返回 `InvalidLockRegister`，状态不发生任何变化。

## 裁决语义

### 内存访问

1. 通过 `MasterId` 找到 MDA，DID 决定使用哪个域的策略列。
2. 收集所有与请求区间相交且有效的 MRGD，按位 OR 合并该 DID 的 RWX 权限。
3. 只有所需权限位在所有相交描述符中被连续覆盖时才放行；区间中任意空洞返回 `IncompleteMapping`。
4. 请求有任何字节落在未映射区域返回 `AddressUnmapped`；命中了区域但域无权限返回 `AccessDenied`。
5. `address + size` 溢出、零长度和非法访问类型直接拒绝。

因此相邻或重叠 MRGD 可以在边界处组合覆盖，但不会因为一个描述符授予了读权限就让另一个域的写请求通过。DMA 请求跨越合法区间末端时会被 `IncompleteMapping` 截断，而不是仅检查起始地址。

### 外设访问

1. 通过 MDA 得到请求域。
2. 检查 PDAC 中该域的 RWX 掩码。
3. 若槽要求信号量，则必须由同一域持有；空闲返回 `SemaphoreNotOwned`，其他域持有返回 `SemaphoreBusy`。

信号量获取不依赖 LK2 的配置锁，因此硬锁后已授权的运行时仲裁仍可工作。

## 单元测试覆盖

`xrdc_tests.cpp` 包含以下场景：

- MDA 的 DID/PA/SA 解析、编码与非法属性拒绝。
- MRGD 起止地址 4 KiB 对齐、空区间和非法权限位拒绝。
- 重叠 MRGD 的 RWX 合并、跨描述符连续覆盖和区间空洞拒绝。
- 非授权域 DMA 读写阻断，以及跨越区域末端的未对齐区间绕过阻断。
- GVLD/LK1 软锁与解锁流程。
- LK2 置位后的域映射修改、区间加宽、增删资源和清锁写入全部拦截。
- PDAC 权限拒绝、信号量空闲状态、跨核抢占、非属主释放和属主转移。

## 使用边界

- 控制器是宿主侧的可移植语义模型，不直接替代 S32G 硬件寄存器；真实寄存器位布局若与可移植 MDA 布局不同，应在宿主适配层完成映射。
- 配置面写入假定只由可信宿主调用；本库负责锁后拒绝，不实现配置者身份认证。
- `XrdcController` 的控制面写入和信号量状态需要由宿主串行化；跨线程并发访问不在本库职责内。
