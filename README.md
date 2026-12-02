车规与工业微控制器在基于 ARMv8-M 架构划分安全固件与非安全应用时，依靠可编程 SAU（Security Attribution Unit）寄存器组（`SAU_CTRL`、`SAU_TYPE`、`SAU_RBAR`、`SAU_RLAR`）与芯片级 IDAU（Implementation Defined Attribution Unit）共同裁决 32 位地址空间的安全属性。如果固件在启动阶段错误配置了重叠的 SAU 区域、`SAU_CTRL.ALLNS` 与 `ENABLE` 组合不当，或安全世界 API 在处理非安全调用方传入的指针与长度时未完整复现 `TT`/`TTA`（Test Target）属性合成与跨区检查语义，攻击者便可传入横跨 Non-Secure 与 Secure SRAM 边界的缓冲区，借混淆代理人（Confused Deputy）读写安全密钥或把非安全跳转导向非法 NSC 入口。

为嵌入式固件安全审计宿主实现可嵌入、零外部依赖的 C++17 核验库，离线建模并核验 ARMv8-M SAU 与 IDAU 安全属性配置及跨安全态访问请求。配置解析须按 32 位小端寄存器格式解码 `SAU_CTRL`（bit 0 `ENABLE`、bit 1 `ALLNS`）、`SAU_TYPE.SREGION`（支持区域上限）及每条启用的 `SAU_RBAR`（高 27 位基址，32 字节对齐）与 `SAU_RLAR`（高 27 位上限地址低 5 位隐含补 `0x1F`、bit 1 `NSC`、bit 0 `ENABLE`），严格拒绝 `RBAR > RLAR` 倒置区间、保留位非零、越出 `SREGION` 索引以及两条已启用 SAU 区域发生任意字节重叠（按规范重叠区自动退化为最高安全等级并报告配置缺陷）。属性合成引擎须结合调用方注入的 IDAU 区域表（含 `Exempt`、`NS`、`NSC`、`S` 四态及区域编号）精确执行 ARMv8-M 安全等级合并规则：除 IDAU 显式标记 `Exempt` 外，对任意 32 位地址取 SAU 与 IDAU 两者中更高安全级别（`S > NSC > NS`），并支持与 MPU 权限表联动复现 `TT`/`TTT`/`TTA`/`TTAT` 查询结果（返回 `S`、`NSRW`、`NSR`、`SRW`、`SR`、`SREGION` 与 `IRVALID`/`SRVALID`）。安全检查接口须对任意 `[base, base + size)` 跨态缓冲区请求校验 32 位加法无回绕溢出、区间内所有字节均连续归属 Non-Secure 且具备调用方特权级读写权限，拦截半跨 Secure 边界的指针攻击；同时对所有标为 `NSC`（Non-Secure Callable）的区域审计指令镜像，验证公开入口点严格位于 4 字节对齐且首条 16 位指令为 `SG`（`0xE97F 0xE97F`）的合法 veneer，禁止将可写数据段标为 `NSC` 或把 `NSC` 与非安全代码混置于同一 32 字节粒度槽内。交付纯 C++17 标准库头文件、实现源码、CMake 配置与单元测试，覆盖 `ENABLE`/`ALLNS` 组合裁决、SAU 重叠区检出、SAU+IDAU 安全级提升、跨安全态边界指针与 32 位溢出拦截及非 `SG` 入口伪造 `NSC` 阻断。

## 交付内容

- `include/armv8m_sau.h`：公共 API、寄存器辅助函数和属性/查询结果类型。
- `src/armv8m_sau.cpp`：零外部依赖的 C++17 实现。
- `tests/test_armv8m_sau.cpp`：不依赖第三方测试框架的单元测试。
- `CMakeLists.txt`：静态库、测试目标和 CTest 注册。

## 关键语义

- `SAU_CTRL.ENABLE=0` 时所有 SAU 区域被忽略，但未覆盖地址仍按 `ALLNS` 裁决：`ALLNS=0` 为 Secure，`ALLNS=1` 为 Non-Secure。IDAU 始终参与最终合并。
- `ENABLE=1` 时已启用区域优先于默认背景；区域外仍按 `ALLNS` 裁决。重叠 SAU 区域会报告 `OverlappingSauRegions` 缺陷，并在重叠字节上选择最高安全等级。
- IDAU 的 `Exempt` 具有独立语义，不被普通 `S > NSC > NS` 合并吞并；安全检查不会把 Exempt 当作 Non-Secure 缓冲区。
- `check_non_secure_buffer` 逐段覆盖整个半开区间，要求所有字节为 NS 且通过对应特权级的 NS MPU 权限检查。`[base, base+size)` 的端点加法若超过 32 位可表示范围即返回 `Overflow`。
- `test_target` 的 `T` 标志（TTT/TTAT）选择非特权 MPU 权限，`A` 标志（TTA/TTAT）选择 Non-Secure 访问视图；结果同时包含 ARM TT_RESP 编码所需的 SAU/IDAU/MPU 区域字段。
- `audit_nsc` 检查每个有效 NSC 区间的 32 字节槽、Secure MPU 可写权限以及调用方提供的公开入口点。入口必须 4 字节对齐、归属 NSC，且第一个 16 位半字为 `0xE97F`（小端字节 `7F E9`）。

## 使用示例

```cpp
#include "armv8m_sau.h"

using namespace armv8m;

auto parsed = parse_sau_registers_le(ctrl_le, type_le, region_words_le, 8);
if (!parsed.accepted) {
  // 保留位、索引、倒置区间等致命错误
  return audit_failure(parsed.diagnostics);
}

IdauConfig idau;
idau.regions.push_back(IdauRegion{0x20000000u, 0x2000FFFFu,
                                  IdauState::NS, 3});
idau.default_state = IdauState::S;

MpuConfig mpu;
mpu.enabled = true;
MpuRegion ns_ram;
ns_ram.base = 0x20000000u;
ns_ram.limit = 0x2000FFFFu;
ns_ram.secure = false;
ns_ram.number = 1;
ns_ram.unprivileged = MpuPermissions{true, true, true};
mpu.regions.push_back(ns_ram);

SecurityModel model(parsed.config, idau, mpu);
const auto check = model.check_non_secure_buffer(
    0x20000000u, 0x100, Privilege::Unprivileged, BufferAccess::ReadWrite);
if (!check.ok) {
  // 拒绝跨 Secure 边界、溢出或无权限指针
}

const auto tt = model.test_target(0x20000000u, TtVariant::TTA);
if (!tt.S && tt.NSRW) {
  // Non-Secure 目标且 NS 读写权限成立
}
```

## 构建与测试

```sh
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build
ctest --test-dir build --output-on-failure
```
