# ia64-memory-isolation

面向关键指令集仿真宿主的纯 C++17、零外部依赖 IA-64（Itanium）分段区域与特权门访存控制库。库以静态库形式构建，不依赖第三方测试框架；单测使用内置断言并由 CTest 注册。

## 实现范围

- 64 位虚拟地址高 3 位 `VA[63:61]` 索引 `RR0..RR7`。
- 每个区域寄存器保存 24 位 RID、首选页尺寸 `PS`（本仿真用页大小指数 `12..28` 表示，覆盖 4 KiB..256 MiB）和 VHPT 使能位 `VE`。
- 将 `RID[23:0]` 与 `VA[60:0]` 拼接为 85 位全局地址 `GlobalAddress`（`low()` 为低 64 位，`high()` 为高 21 位）。
- 支持变长页 TLB，以及 short/long 两种 VHPT 条目的高层检索和原始字编解码。
- 解析 P/A/D、2 位 PL、3 位 AR（`AR=7` 为提权门）和 24 位 Protection Key。
- `PSR.pk=1` 时扫描 `PKR0..PKR15` 的 `v/key/rd/wd/xd`；缺键、重复键冲突或禁用权限均返回具体密钥异常。
- `EPC` 仅接受 `AR=7`、`PSR.cpl >= TLB.PL`、目标 `PL < PSR.cpl` 且非推测上下文；拒绝降权和推测提权。
- 跨页非对齐请求按页切分并逐页解析、鉴权和校验；所有检查通过后才提交 A/D、TLB 缓存和 CPL 变更。
- 检查 64 位地址加法回绕，并按物理帧区间检测跨区域/RID 帧别名。

## 目录

- `include/ia64_memory/ia64_memory.h`：公共 C++17 API、寄存器和结果类型。
- `src/ia64_memory.cpp`：地址拼接、TLB/VHPT、PKR、特权门、事务计划和回滚实现。
- `tests/test_ia64_memory.cpp`：无外部依赖的单元测试。
- `CMakeLists.txt`：静态库、测试可执行文件和 CTest 配置。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

也可以直接运行测试程序：

```sh
./build/ia64_memory_tests
```

仅编译库：

```sh
clang++ -std=c++17 -Wall -Wextra -Wpedantic -Iinclude -c src/ia64_memory.cpp -o ia64_memory.o
```

## 宿主调用示例

```cpp
#include "ia64_memory/ia64_memory.h"

using namespace ia64mem;

VectorMemory ram(1u << 16);
ProtectionUnit cpu(ram);

cpu.regions()[0] = make_region_register(/*rid=*/0x123456,
                                        /*preferred_page_size_bytes=*/4096,
                                        /*vhpt_enabled=*/false);
cpu.set_cpl(3);

TlbEntry page{};
page.valid = true;
page.region = 0;
page.rid = 0x123456;
page.virtual_base = 0x1000;
page.page_shift = 12;
page.physical_base = 0x1000;
page.present = true;
page.pl = 3;
page.access_rights = 2;  // AR=2: read/write
page.protection_key = 0x000001;
cpu.add_tlb_entry(page);

std::uint8_t buffer[4] = {};
AccessResult result = cpu.read(0x1000, buffer, sizeof(buffer));
if (!result.ok) {
    // result.fault.code / message / address / pkr_index
}
```

PKR 与 EPC：

```cpp
cpu.set_protection_keys_enabled(true);
ProtectionKeyRegister pkr{};
pkr.valid = true;
pkr.key = 0x000001;
pkr.read_disabled = false;
pkr.write_disabled = false;
pkr.execute_disabled = false;
cpu.protection_keys()[0] = pkr;

TlbEntry gate{};
gate.valid = true;
gate.region = 0;
gate.rid = 0x123456;
gate.virtual_base = 0x2000;
gate.page_shift = 12;
gate.physical_base = 0x2000;
gate.present = true;
gate.pl = 0;
gate.access_rights = 7;  // AR=7 privilege gate
gate.protection_key = 0x000001;  // Matches the enabled PKR above.
cpu.add_tlb_entry(gate);

EpcResult epc = cpu.epc_enter(0x2000, /*target_pl=*/0);
// 成功后 cpu.processor_status().cpl == 0
```

宿主也可以实现 `MemoryBackend`，把库的鉴权和翻译结果接入仿真器自己的物理内存；`authorize()` 只生成逐页计划，不修改 A/D、CPL 或 TLB。

## 事务与回滚语义

`read()`、`write()`、`fetch()` 和 `epc_enter()` 都先构造完整的 `AccessResult.pages` 计划。计划阶段完成地址回绕、区域寄存器、TLB/VHPT 解析、P 位、PL/AR、PKR、跨页和帧别名检查；任一页面失败时直接返回 `FaultInfo`，不会提交后续 A/D 位、TLB 缓存项或 `PSR.cpl`。只有全部页面通过后才提交元数据和执行后端 I/O。

默认别名策略为 `AliasPolicy::CrossRegion`：不同区域索引或 RID 的物理页区间重叠会触发 `FrameAlias`。可用 `set_alias_policy()` 改为关闭检测或拒绝任意不同虚拟映射之间的重叠。

## 测试覆盖

- 85 位全局地址拼接、区域索引、4 KiB..256 MiB 页几何和地址回绕。
- TLB 读写对 A/D 位的更新。
- 跨页非对齐读/写的逐页切分、物理段翻译和数据复制。
- 第二页权限失败时 A/D、TLB、CPL 与已计划数据的原子回滚。
- VHPT miss 后失败不安装 TLB；short/long 格式检索及 PTE 编解码往返。
- PKR 缺键、双匹配冲突、rd/wd/xd 禁用和唯一有效键放行。
- AR=7 EPC 成功提权、降权拒绝、非门 AR 拒绝、CPL 检查失败、推测拒绝和跨页门逐页校验。
- 64 位回绕阻断和跨区域同物理帧别名阻断。
