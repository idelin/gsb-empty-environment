# Xtensa MPU 安全隔离引擎

纯 C++17、零外部依赖的 Xtensa MPU 行为模型。它面向嵌入式 DSP 固件安全仿真宿主，提供可静态链接的段表管理、权限更新和访存裁决，不依赖操作系统、框架或第三方库。

## 核心模型

- 固定 32 条前景保护段（V + 32 位起始地址 + 4 位 AR + 9 位 MT + 锁定位）和 16 条静态背景映射。
- `MPUENB[31:0]` 按位选择前景段；未命中或未启用的前景区间回落到背景表。
- 有效段按起始地址单调非递减排列；更新先构造候选表，全部校验通过后才提交，因此失败写入不会留下部分状态。
- 段锁只增不减。锁定的表项不可修改，且其后一条表项的起始地址也不可修改。
- 访存先按前景段、背景区和访问端点切成区间，再对每个区间独立核验当前特权环权限；任一区间失败则整次访问失败。
- 地址加长度按 64 位计算，拒绝回绕 32 位地址空间的访问。

### 4 位 AR 编码

AR[1:0] 是内核环权限，AR[3:2] 是用户环权限：

| 每环 2 位 | 权限 |
|---|---|
| `00` | 无访问 |
| `01` | 只读 |
| `10` | 读写 |
| `11` | 读写执行 |

读操作要求非零权限；写操作要求 `10` 或 `11`；取指要求 `11`。AR 只有低 4 位合法，带高位保留码（例如 `0x10`）的更新会被拒绝。MT 使用 9 位字段，越界编码同样被拒绝。

### 背景表

默认背景表把 4 GiB 地址空间分成 16 个连续的 256 MiB 区间，内核拥有读写执行权限，用户无权限。背景表在构造后只读，宿主也可以传入自定义 `BackgroundMap`；自定义表必须从 `0x00000000` 开始、连续覆盖到 `0xffffffff`。

## 使用示例

```cpp
#include "xtensa_mpu/xtensa_mpu.hpp"

using namespace xtensa_mpu;

MpuEngine mpu;

SegmentDescriptor text{};
text.start_address = 0x1000;
text.valid = true;
text.access_rights =
    makeAccessRights(RingAccess::Read, RingAccess::Read);
mpu.writeSegment(0, text);  // V=1, 起始地址 32 位对齐

SegmentDescriptor data{};
data.start_address = 0x2000;
data.valid = true;
data.access_rights =
    makeAccessRights(RingAccess::ReadWrite, RingAccess::ReadWrite);
mpu.writeSegment(1, data);

mpu.setEnabledMask(0x3u);  // MPUENB[0] 和 MPUENB[1] 使能

auto report = mpu.checkWrite(0x1ffc, 8, PrivilegeRing::User);
if (!report.allowed) {
    // report.denied_address == 0x1ffc
    // report.denied_segment == 0
    // report.fault == AccessFault::WriteDenied
}
```

跨段访问的 `AccessReport` 会保留每个已检查区间的来源段、AR、MT 和裁决结果；`crossed_boundary` 表示访问越过区间边界。即使前面的区间通过，只要后续区间失败，整次访问仍为失败。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

库目标为 `xtensa_mpu`，CMake 别名 `xtensa_mpu::xtensa_mpu`。作为子目录嵌入：

```cmake
add_subdirectory(path/to/xtensa_mpu)
target_link_libraries(firmware_host PRIVATE xtensa_mpu::xtensa_mpu)
```

测试覆盖：

- 乱序有效段写入、非法下移、失效段重新启用时的顺序校验。
- 段锁及“锁定项下一条起始地址不可变”规则。
- 跨相邻段边界的多字节读、写、取指逐段核验。
- 内核环/用户环读、写、执行越权，以及在段边界处混合权限时的整次阻断。
- `MPUENB` 关闭后的背景回退、背景边界、地址空间末端和 `addr + size` 回绕。
- AR/MT 保留编码、背景表完整性和事务失败后的表状态不变性。

## 边界说明

该引擎只裁决地址、长度、特权环与段权限，不模拟实际缓存一致性、总线主设备、DMA、异常注入或 TLB。`MpuEngine` 不是线程安全的；多个宿主线程需自行加锁或按核实例化。段起始地址按 32 位字对齐校验，若目标 Xtensa 配置要求更粗的 `MPU_ALIGN`，调用方应在写入前自行约束。

## 文件布局

```text
include/xtensa_mpu/xtensa_mpu.hpp   公共 API
src/xtensa_mpu.cpp                  段表与访存裁决实现
tests/test_xtensa_mpu.cpp           零依赖单元测试
CMakeLists.txt                      静态库、CTest 与安装规则
```
