# S3BootScriptGuard

面向固件 S3 唤醒安全宿主的 C++17 **ACPI S3BootScript 操作码流核验与沙箱重放库**。

S3 唤醒时，固件按顺序重放启动期写入内存的 `EFI_BOOT_SCRIPT_TABLE` 操作码流，
重新配置内存控制器、芯片组寄存器与安全锁定位。若脚本表在操作系统运行期被
篡改，攻击者可借 `MEM_WRITE` / `IO_WRITE` / `PCI_CONFIG_WRITE` /
`DISPATCH` 等操作码在高特权唤醒阶段写入任意寄存器或跳转任意代码。
本库在宿主侧提供：

- 小端线格式解码与严格结构校验（头部、变长记录、长度覆盖、整数溢出、跨尾截断、终止符与尾部载荷）；
- 宿主注入的安全策略执行（内存只读/禁写区间、内存写授权白名单、I/O 端口策略、PCI 配置寄存器黑名单、`DISPATCH` 精确地址白名单、`MEM_POLL` 对齐与超时上限）；
- 预检（`VerifyTable`）与沙箱重放（`ReplayTable`）两阶段、重放时二次策略校验（纵深防御）；
- 纯 C++17 标准库实现的 SHA-256 完整性摘要与启动期锁定哈希比对；
- 确定性软件总线 `SandboxBus`（稀疏内存 / 64 KiB I/O / 稀疏 PCI 配置空间）与可替换的 `IExecutionBus` 宿主后端；
- 零第三方依赖、CMake 构建、自包含测试框架与覆盖全部关键攻击场景的测试集。

## 目录结构

```
include/s3boot_guard/
  WireFormat.hpp    线格式常量、操作码/位宽枚举、小端读写、溢出检查、PCI 地址编解码
  Sha256.hpp        FIPS 180-4 SHA-256（流式 + 一次性 + hex + 常量时间比较）
  Policy.hpp        MemoryRange / PciBlockRule / Policy 宿主策略模型
  Model.hpp         解码记录模型（Write/ReadWrite/MemPoll/Dispatch/Information）
  Decoder?          解码接口声明（Model.hpp），实现位于 src/Decoder.cpp
  Verifier.hpp      VerifyTable 预检与 CheckRecordPolicy 策略评估
  Replay.hpp        IExecutionBus / SandboxBus / ReplayTable
  ScriptBuilder.hpp 规范脚本构造器（测试与宿主生成黄金脚本）
  S3BootScript.hpp  一键包含的总头文件
src/                Sha256.cpp / Decoder.cpp / Verifier.cpp / Replay.cpp
tests/              自注册测试框架与 5 个测试翻译单元（共 30 个用例）
examples/           basic_usage.cpp：合法脚本核验重放 + 两类攻击拦截演示
```

## 构建与测试

```bash
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure

# 或直接运行测试二进制
./build/s3bs_tests
./build/s3bs_example
```

要求：支持 C++17 的编译器（Apple Clang / GCC / Clang）与 CMake ≥ 3.16。
可用 `-DS3BS_BUILD_TESTS=OFF`、`-DS3BS_BUILD_EXAMPLES=OFF` 关闭对应目标。

带 AddressSanitizer / UndefinedBehaviorSanitizer 的验证构建：

```bash
cmake -S . -B build-asan \
  -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer"
cmake --build build-asan -j
ctest --test-dir build-asan --output-on-failure
```

## 线格式（与 UEFI PI S3 Resume / EDK2 `PiS3BootScript` 编码一致）

所有多字节整数均为小端，按字节流显式读取（不使用打包结构体强转）。

**表头部（8 字节）**

| 偏移 | 大小 | 字段 | 校验值 |
|---:|---:|---|---|
| 0 | 1 | `OpCode` | `0xAA`（`EFI_BOOT_SCRIPT_TABLE_OPCODE`） |
| 1 | 1 | `Length` | `8`（头部长度） |
| 2 | 2 | `Version` | `0x0001`（小端） |
| 4 | 4 | `TableLength` | 整表字节数（含头部与 `0xFF`），且 ≤ 缓冲区大小与 `Policy::protected_buffer_limit` |

**记录公共头**：`[0]=OpCode`、`[1]=Length`（整条记录字节数，含这 2 字节）。
流以单个 `0xFF`（`EFI_BOOT_SCRIPT_TERMINATE_OPCODE`，无 Length 字段）结束。

支持的操作码与布局：

| 操作码 | 值 | 固定前缀 | 操作数 |
|---|---:|---:|---|
 `IO_WRITE` / `MEM_WRITE` / `PCI_CONFIG_WRITE` | `0x00/0x02/0x04` | 15 | `Width u8 @2`、`Address u64 @3`、`Count u32 @11`、`Data[Count*WidthBytes] @15` |
| `IO_READ_WRITE` / `MEM_READ_WRITE` / `PCI_CONFIG_READ_WRITE` | `0x01/0x03/0x05` | 11 | `Width @2`、`Address u64 @3`、`Data[w] @11`、`DataMask[w] @11+w`；语义 `new=(read & Mask)|Data` |
| `MEM_POLL` | `0x0E` | 27 | `Width @2`、`Address u64 @3`、`DelayUs u64 @11`、`LoopTimes u64 @19`、`BitMask[w] @27`、`BitValue[w] @27+w`；就绪条件 `(read & BitMask)==BitValue` |
| `DISPATCH` | `0x08` | 10 | `EntryPoint u64 @2` |
| `DISPATCH_2` | `0x09` | 18 | `EntryPoint u64 @2`、`Context u64 @10` |
| `INFORMATION` | `0x0A` | 6 | `InformationLength u32 @2`、`Information[] @6`（重放为空操作，仅调试） |

位宽枚举仅接受 `0..3`：`Uint8=1`、`Uint16=2`、`Uint32=4`、`Uint64=8` 字节。
`SMBUS(0x06)`、`STALL(0x07)`、`PCI_CONFIG2_*(0x0B/0x0C)`、`IO_POLL(0x0D)`、
`PCI_CONFIG_POLL(0x0F)`、`I2C_EXECUTE(0x10)` 等已知但不在本库验证集合内的
标准操作码一律 **fail-closed 拒绝**；任何未分配/保留值报 `UnknownOpcode`。

每条记录校验：`Length >= 固定前缀 + 依据 Width 与 Count 计算的操作数总字节数`，
所有长度乘法/加法使用溢出检查；`Offset + Length <= TableLength`；
必须出现合法 `0xFF`；默认禁止 `0xFF` 与 `TableLength` 之间存在隐匿字节
（可通过 `Policy::reject_trailing_after_terminator=false` 按策略放宽）。

PCI 地址采用 `EFI_PCI_ROOT_BRIDGE_IO_PROTOCOL_PCI_ADDRESS` 的打包形式：
`regLow | (function<<8) | (device<<16) | (bus<<24) | (regHigh<<32)`，
库内 `DecodePciAddress/EncodePciAddress` 负责转换。

## 安全策略模型

`s3bs::Policy` 由宿主通过可信通道注入：

- `protected_buffer_limit`：宿主声明的受保护缓冲区上限，`TableLength` 不得超过；
- `memory_deny_ranges`：固件只读区、安全锁存 MMIO、熔丝/锁定位区间，任何
  `MEM_WRITE` / `MEM_READ_WRITE` 写跨度与之重叠即 `WriteToProtectedMemory`；
- `memory_allow_ranges`：非空时为内存写白名单，写跨度必须完整落在某个区间内，
  否则 `WriteToUnauthorizedMemory`（默认拒绝未授权区间）；
- `io_deny_ranges` / `io_allow_ranges`：I/O 端口区间策略（如 `0xCF8–0xCFF`
  PCI 配置机制端口、`0xCF9` 复位端口）；
- `pci_blacklist`：`PciBlockRule` 支持 BDF 精确/通配与寄存器半开区间，
  覆盖锁存/配置保护寄存器；
- `allowed_dispatch_entries`：`DISPATCH`/`DISPATCH_2` 目标必须与表中某个
  地址**精确相等**；白名单为空则所有 dispatch 被阻断；
- `enforce_poll_alignment`、`max_poll_delay_us`、`max_poll_total_timeout_us`
  （`delay * LoopTimes`，溢出即拒）、`max_poll_loop_times`：防止 `MEM_POLL`
  错位访问与无限挂起；
- `has_locked_hash` / `locked_sha256` / `hash_scope`：启动期锁定的 SHA-256，
  可选整表（`WholeTable`，对 `[0, TableLength)`）或操作码流
  （`OpcodeStream`，对 `[8, 终止符+1)`），使用常量时间比较。

`VerifyTable` 返回 `VerificationReport`（`valid`、带偏移/操作码/代码的
`Issue` 列表、解码后的 `ParsedTable`、两个摘要）。`ReplayTable` 在执行每条记录
前会再次调用 `CheckRecordPolicy`，因此即使调用方绕过预检直接构造 `ParsedTable`，
重放路径仍强制执行同一策略；`require_verified=true`（默认）时未通过预检的表
完全不执行。

## 宿主集成示例

```cpp
#include "s3boot_guard/S3BootScript.hpp"
using namespace s3bs;

Policy policy;
policy.protected_buffer_limit = hostProtectedBufferSize;
policy.memory_deny_ranges.push_back({0xFED1F000, 0xFED1F100, "latch"});
policy.pci_blacklist.push_back(
    PciBlockRule::RegisterRange(0, 31, 0, 0xA0, 0xA8, "lock"));
policy.allowed_dispatch_entries = {0x10000, 0x10010};
policy.SetLockedSha256Hex(hostLockedHashHex);  // 启动期从可信锁定值注入

VerificationReport report = VerifyTable(scriptBytes, scriptSize, policy);
if (!report.valid) {
    // 记录 report.Summary()，中止 S3 唤醒并进入恢复/告警路径。
    return;
}

HostFirmwareBus bus;                 // 实现 IExecutionBus：对接真实 MMIO/IO/PCI
ReplayOptions opts;
opts.dispatch_handler = [](uint64_t entry, uint64_t ctx) {
    // 仅当目标已通过白名单校验才会被调用；在此跳入受保护的入口 trampoline。
    return true;
};
ReplayResult result = ReplayTable(report, policy, bus, opts);
```

离线沙箱/测试可直接使用 `SandboxBus`，它把所有访问建模到确定性内存/IO/PCI
状态并记录 `trace`，便于断言攻击被阻断且无副作用。

## 测试覆盖

`./build/s3bs_tests` 包含 30 个自注册用例，关键场景：

- 正常 10 操作码脚本的完整解码、预检与沙箱重放（内存/IO/PCI/RMW 语义/轮询/
  两类 DISPATCH 回调与总线副作用断言）；
- 篡改 `DISPATCH`/`DISPATCH_2` 目标至非白名单地址（含近似地址、空白名单
  fail-closed）被阻断，且 `VerifyAndReplay` 零执行；
- `MEM_WRITE`/`MEM_READ_WRITE` 越权改写 PCH 安全锁存 MMIO、Flash 只读区与
  未授权内存区间被拦截，沙箱中锁存寄存器保持原值；
- `PCI_CONFIG_WRITE`/`PCI_CONFIG_READ_WRITE` 命中 `B0:D31:F0 0xA0–0xA7`、
  `0xD0` 黑名单及通配规则被阻断且无 PCI 副作用；
- `IO_WRITE` 命中 `0xCF8–0xCFF` 拒绝；
- `Count=0xFFFFFFFF` + `Uint64` 的操作数溢出/长度覆盖检出、记录跨表尾截断、
  记录头截断、`Length` 不足、整数溢出原语；
- 缺少 `0xFF` 终止符、终止符后隐匿载荷（默认拒绝/策略放宽两种行为）、
  `TableLength` 超缓冲区与超宿主上限；
- 未知操作码 `0x77`、记录位置出现 `0xAA`、标准但不支持的 `STALL/IO_POLL`
  全部拒绝；非法 Width（`5`）拒绝；
- SHA-256 标准向量（空串/`abc`/双块/100×`a`）、流式一致性、hex 解析与常量时间比较；
- 整表/操作码流锁定哈希匹配与单字节篡改失配；
- `MEM_POLL` 非对齐、延迟上限、`delay*LoopTimes` 溢出、循环数上限、
  重放超时与“读两次后就绪”的动态总线模型；
- 3000 次随机字节 + 2000 次变异合法表 + 1000 次解码重放的健壮性模糊测试
  （配合 ASan/UBSan 构建验证无越界/UB）。

## 安全说明

- 解码器对不可信输入全程边界检查，不使用未对齐结构体指针、不依赖异常安全边界外的假设；
- 策略判定在预检与重放两处执行；摘要比较使用常量时间；
- 库不执行任何真实代码：`DISPATCH` 仅通过宿主提供的 `dispatch_handler` 回调，
  且回调前已完成精确白名单校验；默认 `SandboxBus` 不产生任何宿主副作用；
- 本库是策略执行与核验组件，宿主仍需以可信通道保护 `Policy` 与锁定哈希
  （例如在锁定前由启动期可信根计算并保存哈希、将策略置于不可篡改的早期固件上下文）。
