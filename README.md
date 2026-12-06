# Nios II TLB 隔离引擎

纯 C++17 标准库、无堆分配、无异常抛出的 Nios II 软件管理 TLB 仿真内核，供内存译码与异常分发模块直接嵌入。实现位于 `include/nios2/tlb_isolation.hpp`。

## 核心语义

- `TLBMISC.PID` 与 TLB 条目 PID 域匹配；`G=1` 的全局页跳过 PID 比较。
- 按访问类型分别仲裁 `R/W/X`：读只检查 `R`，写只检查 `W`，取指只检查 `X`。
- 支持 `PTEADDR.VPN/PTBASE`、`TLBACC.PFN/C/G/R/W/X/IG`、`TLBMISC.PID/WAY/WE/RD/D/PERM/BAD/DBL` 的真实位域。
- 写 `TLBACC` 且 `TLBMISC.WE=1` 时提交 TLB 条目并递增 `WAY`；写 `TLBMISC.RD=1` 时从 TLB 回填 `PTEADDR`、`TLBACC` 与 PID。
- 非特权态写入 `PTEADDR`、`TLBACC`、`TLBMISC` 立即失败，控制寄存器与 TLB 条目保持不变。
- 同 VPN 且 PID 域重叠的跨路条目、以及可选的缓存属性物理别名会触发 `AliasConflict`，失败写入不提交任何 TLB 或寄存器变更。
- `translateRange` 逐页校验跨页访问；任一页越权立即返回失败，不返回首段物理地址，并锁存异常。
- 用户态访问 `0x80000000` 以上监督者分区会产生 supervisor-only 异常；可通过配置启用监督者分区 TLB 旁路。
- 异常状态保持锁存，直到 `clearException()` 或 `takeException()`；`PERM`、`BAD`、`DBL`、`D` 同步写入 `TLBMISC`。

## 接口示例

```cpp
#include "nios2/tlb_isolation.hpp"

nios2::Config config;
config.entries = 16u;
config.ways = 4u;
config.pid_bits = 8u;

nios2::TlbIsolationEngine engine(config);

nios2::TlbEntry page;
page.vpn = 0x20u;
page.pfn = 0x100u;
page.pid = 1u;
page.read = true;
page.write = false;
page.execute = false;

engine.map(0u, page);
engine.setPid(1u);

nios2::Translation hit = engine.translate(0x20345u, nios2::AccessType::Read);
nios2::Translation write = engine.translateRange(
    0x20FFEu, 4u, nios2::AccessType::Write);

if (!write.valid) {
    const nios2::ExceptionState& fault = engine.exceptionState();
    nios2::AccessType type = fault.access;
    std::uint32_t address = fault.request_address;
    int cause_code = fault.nios_cause;
}
```

控制寄存器也可通过通用入口访问：

```cpp
const std::uint32_t vpn = page.vpn;
const std::uint32_t pid = page.pid;
const std::uint32_t tlbacc = nios2::TlbIsolationEngine::encodeTlbAcc(page);

engine.writeControlRegister(nios2::Register::PteAddr, vpn << 2);
engine.writeControlRegister(nios2::Register::TlbMisc,
                             (1u << 18) | (pid << 4));
engine.writeControlRegister(nios2::Register::TlbAcc, tlbacc);
```

## 构造与限制

- `Config::pid_bits` 支持 8 至 14 位。
- `Config::entries` 支持 1 至 256 条，`Config::ways` 支持 1 至 16 路，且条目数必须能被路数整除。
- 默认配置为 16 条、1 路、8 位 PID；默认运行于 `Privilege::Supervisor`。
- 固定容量数组避免动态分配；对象可栈分配或作为静态成员嵌入仿真器。
- `map`、`flush*`、`setPrivilege` 属于仿真器管理接口；硬件语义的权限检查适用于 `writePteAddr`、`writeTlbAcc`、`writeTlbMisc`。

## 构建与测试

```sh
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

CMake 导出 `nios2_tlb_isolation`、`nios2::tlb_isolation` 与 `tlb_isolation` 三个链接目标。兼容头文件 `tlb_isolation.hpp` 与 `nios2_tlb_isolation.hpp` 提供全局类型别名。
