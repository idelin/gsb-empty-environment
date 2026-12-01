# AMD-Vi（IOMMU）直通安全核验库

一套可嵌入 VMM 的 C++17 静态库，在向硬件提交 **Device Table** 与
**Interrupt Remapping Table** 之前，对原始小端二进制镜像执行全量
架构级安全校验。库本身零外部依赖（仅使用 C++17 标准库），以头文件加
静态库形式交付，并按
`-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译。

## 目录结构

```
include/amdvi/
  amdvi.hpp          公共 API：错误码、策略、内存接口、Verifier、报告
  amdvi_layout.hpp   AMD-Vi 位布局常量（DTE / PTE / IRTE）
  amdvi_util.hpp     小端读取、区间合并、首 1 位编码等内联工具
src/
  amdvi_verifier.cpp FlatMemoryImage、位图展开、报告与 Verifier 入口
  amdvi_engine.cpp   DTE 解析、DomainID 别名、设备级编排
  amdvi_engine_tables.inc  页表遍历与 IRTE 核验（引擎私有片段）
tests/
  test_amdvi.cpp     17 个攻击/合规场景单元测试
  test_helpers.hpp   零依赖微型断言框架与二进制构造助手
```

## 构建与测试

```sh
make            # 生成 build/libamdvi_verify.a
make test       # 编译并运行全部单元测试
```

也可使用 CMake：

```sh
cmake -S . -B build-cmake
cmake --build build-cmake
ctest --test-dir build-cmake
```

集成到 VMM 时，链接 `libamdvi_verify.a` 并包含 `include` 目录即可。

## 核验能力

### 1. Device Table Entry（256 位）

- `V/TV/IV/GV` 位组合与租户策略一致性（强制翻译、强制中断重映射）。
- `Mode` 字段 0–6 合法性，值 7 判为保留编码。
- 各 dword 保留位必须全零（GV 模式与非 GV 模式使用不同掩码）。
- `DomainID` 跨租户别名冲突：同一 DomainID 被不同 `tenantId` 复用时，
  对冲突双方各产出一条确定性诊断。
- I/O 页表根指针与中断重映射表根指针的 4 KiB 对齐、非空与
  `MAXPHYADDR` 越界检查。
- `IntCtl` 拦截 legacy/pass-through（0）与保留编码（3），VAPIC（2）
  仅在策略显式允许时接受。

### 2. I/O 页表精确遍历

- 从根表按 `NextLevel = 当前层级 - 1` 精确下钻，支持 1–7 级。
- 大页尺寸由地址字段“连续低位 0 后的首个 1”确定：
  4 KiB、2 MiB、1 GiB 及任意 `NextLevel` 大页编码；首 1 位超过本层
  边界判 `PteInvalidLargePage`，基址未按编码尺寸对齐判
  `PteLargePageAlignment`。
- 权限位 `IR/IW` 沿根到叶逐位求交，覆盖禁止写区或无权限映射分别产出
  `DmaWriteProhibited` / `DmaNoPermission`。
- 物理页所有权检查，越权映射未授权租户页判 `DmaOwnerViolation`。
- 自环（PTE 指回自身表）与跨层别名（复用任一祖先表物理地址）分别
  判 `PteSelfLoop` / `PteCrossLevelAlias`，杜绝无限遍历。
- 可配置 PTE 访问预算，超限判 `WalkLimitExceeded`。

### 3. Interrupt Remapping Table Entry（128 位）

- 基本格式与 VAPIC 格式分别解析，保留位全零约束。
- `RemapEn` 必须置位，否则判 `IrteRemapDisabled`。
- `IntType`、`DestinationID`、`Vector` 与租户允许的 APIC ID 及向量
  窗口逐一比对。
- 拦截未屏蔽的 `PassPW`（pass-through posted write）、VAPIC `SysMgt`
  以及 DTE `IntCtl` legacy 透传，阻断向宿主或其他租户注入未授权中断。
- VAPIC GA 根指针按 40 位字段重组并左移 12 位，校验 4 KiB 对齐、
  `MAXPHYADDR` 与可选的租户所有权。

### 4. 确定性输出

- `Diagnostic` 携带错误码、`DeviceID`、`DomainID`、IRTE 索引、
  冲突物理区间与完整页表路径（表地址、索引、层级、原始 PTE）。
- 每个设备给出已验证可达的 DMA 物理区间，按基址排序并对相邻/重叠
  区间合并，权限位按 OR 聚合，形成确定性合并视图。

## 使用示例

```cpp
#include "amdvi/amdvi.hpp"

amdvi::FlatMemoryImage memory(std::move(blocks));

amdvi::DevicePolicy policy;
policy.tenantId = 1;
policy.allowedDomainIds = {7};
policy.ownedRanges = {{0x100000ULL, 0x6FFFFFULL, true, true}};
policy.allowedApicIds = {42};
policy.allowedVectors = {{32, 63}};

std::map<uint16_t, amdvi::DevicePolicy> policies;
policies[0] = policy;

amdvi::Config config;
config.maxPhyAddrBits = 48;

amdvi::Verifier verifier(memory, policies, config);
auto report = verifier.verify(
    amdvi::DeviceTableImage{/*address=*/0x10000ULL, /*entryCount=*/1});

if (!report.ok()) {
    for (const amdvi::Diagnostic& d : report.allDiagnostics()) {
        // d.code / d.deviceId / d.irteIndex / d.range / d.path
    }
}
```

主机物理内存通过 `IPhysicalMemory` 抽象注入，库不持有任何分配策略；
`FlatMemoryImage` 提供基于离散驻留块的默认实现，VMM 亦可自行实现
该接口以对接真实物理页。

## 单元测试覆盖

17 个用例覆盖：合法多级大页、任意首 1 位大页编码、DTE/PTE 保留位
非零、DomainID 跨租户别名、大页跨租户越界、禁止写区、页表自环、
跨层别名、根指针对齐与 MAXPHYADDR 越界、IRTE 伪造注入（目的/向量/
PassPW）、legacy 透传与重映射禁用、VAPIC SysMgt 与 GA 所有权、
权限交集、位图展开合并、确定性区间视图、非驻留表读故障与严格
ignored-bit 模式。
