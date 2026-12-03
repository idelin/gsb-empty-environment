# RISC-V IOPMP C++17 嵌入式策略库

本库以 header-only 的 C++17 策略库形式，实现 RISC-V IOPMP（I/O Physical Memory
Protection）的访存隔离模型，可直接嵌入 SoC 安全启动服务，在总线发起端（外设 / DMA）
被使能接入之前，完成规则编程、锁定、优先级核验与不可变性验证。

## 能力概览

- **源标识（RRID）映射**：通过 SRCMD 源关联表把每个总线发起端的 Routing Resource ID
  绑定到一个内存域，未映射 RRID 的事务一律拒绝（默认拒绝模型）。
- **物理地址区间匹配**：支持 `OFF` / `TOR` / `NA4` / `NAPOT` 四种编码模式，地址寄存器
  按可配置的最小匹配粒度（`G`，寄存器值 = 物理地址 >> (G+2)）打包。
- **条目顺序优先**：条目 0 优先级最高，按索引升序扫描，**首个匹配条目即决定结果**；
  匹配但权限位不足与完全未匹配会被区分（`Decision::matched`）。
- **边界对齐核验**：对 TOR 上界、NA4 基址、NAPOT 基址/尺寸做严格的对齐与范围检查，
  非法编码在编程阶段即被拒绝并返回明确的 `Status`。
- **锁定与不可变**：条目 L 位、内存域 `MDLCK`、SRCMD 单条锁与全局锁任一生效后，
  后续改写分别返回 `EntryLocked` / `DomainLocked` / `SrcmdLocked`，只有显式 `reset()`
  才能清除（对应上电复位，而非运行期解锁）。
- **安全启动准入门控**：`SecureBootService` 一键完成「编程 → 全量锁定 → 优先级/不可变性
  验证」，未通过验证的设备无法被 `admitSource` 接入。

## 目录结构

```
include/iopmp/
  types.hpp         基础类型、Status、Result<T>、Decision
  address.hpp       地址几何、TOR/NA4/NAPOT 编解码与对齐核验
  entry.hpp         单条目模型与条目级锁定
  domain.hpp        内存域：顺序优先匹配、MDLCK、优先级分析
  srcmd.hpp         SRCMD 源关联表（RRID -> 内存域）与锁定
  iopmp.hpp         顶层 IOPMP 引擎与事务强制
  policy.hpp        声明式策略描述与静态优先级分析
  secure_boot.hpp   安全启动服务：编程/锁定/验证/设备准入
  iopmp_policy.hpp  umbrella 头文件
tests/              28 个断言式单元测试（无外部依赖）
examples/           安全启动集成示例
```

## 地址编码约定

设最小粒度为 `2^(G+2)` 字节（`G=0` 即原生 4 字节）：

- **TOR（Top Of Range）**：条目 i 的区间为 `[reg(i-1)*granule, reg(i)*granule)`，
  索引 0 的下界隐式为 0；下界取最近的前一个非 OFF 条目寄存器。
- **NA4**：4 字节自然对齐区间，仅在 `G=0` 时可用，否则返回 `ModeUnsupported`。
- **NAPOT**：尺寸为 `2^m`（m ≥ G+3），寄存器尾部 `m-(G+3)` 个 1 表示 NAPOT 掩码，
  基址必须按尺寸对齐。

所有编码均通过 `encodeTorTop` / `encodeNa4` / `encodeNapot` 产出，并可用
`decodeRegion` 还原为字节区间 `[base, top)`。

## 快速上手

```cpp
#include "iopmp/iopmp_policy.hpp"
using namespace iopmp;

auto hw = Iopmp::create(IopmpConfig{
    AddressGeometry::create(32, 0).value(),
    /*domainCount=*/1, /*entriesPerDomain=*/2, /*sourceCount=*/2}).value();

IopmpPolicy policy;
policy.geometry = hw.geometry();
policy.domains.push_back(DomainPolicy{{
    {AddressMode::Tor,   0x0000, 0x2000, 0,  /*R=*/true,  /*W=*/false},
    {AddressMode::Napot, 0x8000, 0,     64, /*R=*/true,  /*W=*/true},
}});
policy.sources = {{0, 0}, {1, 0}};

SecureBootService boot(hw);
VerifyReport report = boot.bootstrap(policy);   // 编程 + 锁定 + 验证
if (!report.passed) { /* 拒绝启动，查看 report.findings */ }

auto admission = boot.admitSource(0, 0x1000, AccessType::Read);
// admission.admitted == true
```

## 构建与测试

```sh
cmake -S . -B build
cmake --build build          # 开启 -Wall -Wextra -Werror
ctest --test-dir build      # 3 个测试二进制，共 28 个用例
./build/secure_boot_demo    # 安全启动端到端示例
```

本库为纯头文件库，集成时只需把 `include` 加入包含路径并链接 CMake 的
`iopmp_policy` INTERFACE 目标，不产生运行期依赖，也不使用异常来表达业务错误
（错误统一以 `Status` / `Result<T>` 返回）。

## 验证策略

`SecureBootService::verifyPolicy` 会比对线上硬件状态与期望策略，覆盖：

- 地址几何、域/条目/SRCMD 表规模一致性；
- 每个条目的模式、地址寄存器、R/W 权限位及锁定状态；
- 每个 RRID 的域绑定、单条锁与 SRCMD 全局锁；
- 声明式策略的静态优先级冲突（低索引条目以不同权限遮蔽高索引条目）。

任一项不满足即在 `VerifyReport::findings` 中给出原因，且服务不会进入
`verified` 状态，`admitSource` 因而持续拒绝设备接入。
