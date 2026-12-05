# XMPU/XPPU 总线隔离仲裁库

面向异构 SoC 硬件仿真宿主的 C++17 静态库，提供 Zynq UltraScale+ 风格 XMPU/XPPU 寄存器模型、AXI 事务鉴权、故障锁存与配置保护。仅依赖 C++17 标准库。

## 交付内容

- `include/xmpu_xppu/isolation.hpp`：公开 API、位域常量、寄存器编解码、奇偶算法。
- `src/isolation.cpp`：XMPU/XPPU 仲裁状态机。
- `tests/test_isolation.cpp`：自包含测试，无第三方测试框架。
- `CMakeLists.txt`：静态库、安装规则与 CTest 集成。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

macOS 下已使用 Apple Clang 以 `-Wall -Wextra -Wpedantic -Werror` 验证零告警通过，并通过 ASan/UBSan 运行。

## 嵌入宿主

```cmake
add_subdirectory(path/to/xmpu_xppu_isolation)
target_link_libraries(soc_sim PRIVATE xmpu_xppu::isolation)
```

也可以直接加入 `src/isolation.cpp` 与 `include/` 头文件路径。

## 快速示例

```cpp
#include "xmpu_xppu/isolation.hpp"

xmpu_xppu::Xmpu xmpu;
xmpu_xppu::XmpuControl ctrl;
ctrl.poisonEn = true;
xmpu.writeControl(ctrl);

xmpu_xppu::XmpuRegion region;
region.start = 0x0010'0000;
region.end = 0x0010'0FFF;       // inclusive, aligned 4KB extent
region.smid = 0x050;
region.smidMask = 0x0F0;
region.enable = true;
region.rdAllowed = true;
region.wrAllowed = true;
xmpu.writeRegion(0, region);

auto tx = xmpu_xppu::AxiTransaction{
    0x0010'0200, 16, 0x053, false, false
};
auto verdict = xmpu.arbitrate(tx);
```

```cpp
xmpu_xppu::Xppu xppu;
xppu.configureMasterId(0, 0x120, 0x3FF);
xppu.programAperture(
    0, 0x9000'0000, xmpu_xppu::ApertureSize::kb32,
    0x0000'0001, true);

xmpu_xppu::XppuControl ctrl;
ctrl.aperParityEn = true;
ctrl.midParityEn = true;
xppu.writeControl(ctrl);

auto verdict = xppu.arbitrate(
    xmpu_xppu::AxiTransaction{0x9000'0010, 4, 0x120, false, true});
```

## 仲裁语义

- XMPU 地址范围为包含端点的 `[START, END]`。`START` 必须按 `AlignCfg` 对齐，`END` 必须落在粒度末字节（4KB 为 `...FFF`，1MB 为 `...FFFFF`），且不得越过 40 位地址空间。
- 多个地址命中区域按高编号优先，符合 XMPU 的区域优先级；若任一 `StrictChecking=1` 区域与其他启用区域在同一事务分段内重叠，则判定配置冲突并整段拒绝，不做权限并集。
- `NSCheckType=1` 时安全域必须与 `RegionNS` 匹配：安全事务仅进入 `RegionNS=0`，非安全事务仅进入 `RegionNS=1`。
- `tx.smid` 与区域匹配公式为 `(tx.smid & SMID_MASK) == (SMID & SMID_MASK)`。
- XMPU 未命中区域时使用 `DefRdAllowed` / `DefWrAllowed`。违规结果始终 `error=true`，并在 `PoisonEn=1` 时附加 `poisoned=true`。
- `HideIverr` 在 `CTRL` 中完整编解码并保留，但不改变失败闭合的隔离裁决或故障锁存行为。
- XPPU 对每个事务分段只允许一个覆盖 Aperture；无覆盖窗口拒绝，多重覆盖判为配置冲突。主控选择采用 `(smid & MIDM) == (MID & MIDM)`，多个候选时选择 `MIDM` 位数最多者，平局取低编号。
- XPPU 主控权限位对应 `MASTER_ID` 编号。非安全事务命中 `TZ=0` 时拒绝；`CTRL.Enable=0` 建模为旁路。
- 突发事务按 XMPU 粒度或 XPPU Aperture 边界拆分，逐段鉴权。任一分段失败时整笔事务不产生部分放行结果。
- `LOCK.RegWrDis` 置位后不可清除。除 `clearIsr()` 外，所有配置写操作返回 `FaultKind::locked`，原寄存器内容不变。

## 奇偶分组

- `MASTER_ID`：`MID[9:0] + MIDM[9:0]` 共 20 位，`PARITY[0..4]` 分别覆盖每 4 位一组的偶校验。
- `APER`：`PARITY[0..3]` 覆盖 `MID_0..15` 的四个 4 位组；`PARITY[4]` 覆盖 `MID_16..19 + TZ`，因此 `TZ` 翻转同样可被自检发现。
- `AperParityEn=1` 或 `MidParityEn=1` 时，所有已编程表项会在事务放行前复核。失配立即置位 `ISR.APER_PARITY` / `ISR.MID_PARITY`，锁存事务地址与表项编号。

## 错误与状态

- XMPU `ISR` 位：地址、SMID、安全、权限、严格冲突、对齐、锁写。
- XPPU `ISR` 位：`APER_PARITY`、`MID_PARITY`、访问、安全、配置、锁写。
- `ERR_STATUS1` 保存故障地址低 32 位；`ERR_STATUS2[7:0]` 保存地址高 8 位，`ERR_STATUS2[16:8]` 保存区域或 Aperture/Master 表项编号。
- `clearIsr()` 清除中断标志与故障快照，但不解除 `RegWrDis`。
