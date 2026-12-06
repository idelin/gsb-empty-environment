# la64_isol — LoongArch64 (LA64) LVZ 访存隔离引擎

供自主指令集服务器超管宿主调用的**可嵌入纯 C++17 标准库**访存隔离引擎，
零第三方依赖。它还原 LoongArch64 硬件虚拟化（LVZ）两阶段地址转换
（GVA→GPA→HPA）与直接映射窗口（DMW）控制，并把 RPLV 特权裁决、
GID/ASID 标签 TLB、跨页原子事务、大页帧重叠与 64 位回绕拦截做成可单测的
确定性语义模型。

> 原始任务规格：解析 `CSR.DMW0–DMW3` 的 `VSEG[63:60]` 与 `PLV0–PLV3`
> 使能位；客户机模式（`CSR.GSTAT.PGM=1`）下命中 DMW 的地址仍受二阶段页表
> 约束；遍历 4KB 与大页 PTE 位域（V、D、PLV、NR、NX、RPLV、G、H）；
> RPLV=1 时精确特权级相等裁决，阻断 PLV0 越权访问 PLV3 用户页；维护带
> 8 位 GID 与 10 位 ASID 标签的 TLB；跨页非对齐多字节读写逐页核验；
> 触发 PIF/PIL/PIS/PME/PPI/PNR/PNX 时原子回滚；拦截跨 GID 别名、
> 大页帧重叠与 64 位地址回绕。附源码、CMake 与覆盖 RPLV 越权和跨页回滚的
> 单元测试。

## 架构语义还原

位布局与异常码依据《LoongArch Reference Manual Volume 1》及 Linux/QEMU
LoongArch 头文件核对，关键编码如下。

### CSR 与上下文

| 状态 | 架构位置 | 建模字段 |
| --- | --- | --- |
| `CRMD` | CSR `0x00` | `PLV[1:0]`（0=PLV0 最高特权 … 3=PLV3 最低） |
| `GSTAT` | CSR `0x50` | `PGM` bit0（客户机模式）；`GID[23:16]`（8 位） |
| `ASID` | CSR `0x18` | `ASID[9:0]`（10 位） |
| `DMW0–DMW3` | CSR `0x180–0x183` | `VSEG[63:60]`、`PLV0..PLV3` 使能 `[3:0]`、`MAT[5:4]` |

DMW 命中条件：`VA[63:60] == DMW.VSEG` 且 `DMW.raw` 的第 `currentPLV` 位为 1。
主机模式命中后直接翻译 `PA = VA[PALEN-1:0]`（默认 `PALEN=48`）。

### TLBELO / PTE 位域（LA64）

| 位 | 字段 | 含义 |
| --- | --- | --- |
| 0 | V | 有效 |
| 1 | D | 脏/可写（store 到 D=0 触发 PME） |
| 2–3 | PLV | 页特权级 |
| 4–5 | MAT | 存储访问类型 |
| 6 | G / H | 4K 叶表为全局位 G；大页叶在 PMD/PUD 层与 H（大页标记）**同一位别名**，是否大页由遍历层级判定 |
| 47–12 | PPN | 物理页号（PALEN=48，36 位） |
| 61 | NR | 不可读（load → PNR） |
| 62 | NX | 不可执行（fetch → PNX） |
| 63 | RPLV | 要求当前 PLV 与 PTE.PLV **精确相等** |

页大小由叶层级/`pageShift` 表达：4K=`12`、2M=`21`（PMD 大页）、
1G=`30`（PUD 大页）。

### 异常码（`Fault.ecode`）

`PIL=11`、`PIS=12`、`PIF=13`、`PME=14`、`PPI=15`、`PNR=16`、`PNX=17`。
引擎级拦截（地址回绕、物理越界、GID 别名、大页重叠/未对齐、表冲突）使用
`FaultKind` 的 100+ 枚举并附带可读消息。

### 翻译与隔离流水线

1. **区间检查与切分**：先判定 `[va, va+size)` 是否溢出 64 位地址空间
   （`AddressWrap`），再按 4KiB 边界把非对齐多字节访问切成逐页段。
2. **DMW 判定**：按 `DMW0→DMW3` 顺序匹配 VSEG 与当前 PLV 使能位。
   - `GSTAT.PGM=0`（主机）：DMW 命中即得直接 HPA，绕过页表（真实 DMW 语义）。
   - `GSTAT.PGM=1`（客户机）：DMW 只作为一阶段直映，所得地址视为 GPA，
     **强制再走当前 GID 的二阶段页表**（GPA→HPA）并完成全部 PTE 裁决。
   - 无 DMW 且客户机模式：一阶段 `GVA→GPA`（GID+ASID 标签 TLB/页表），
     随后二阶段 `GPA→HPA`（按 GID 独立的 stage-2 根表）。
   - 无 DMW 且主机模式：单级页表 `VA→HPA`。
3. **TLB**：64 项全相联、LRU 近似替换；键含 8 位 GID 与 10 位 ASID。
   GID 始终严格比较（跨 GID 绝不别名命中并计数 `gidMismatchRejects`）；
   `G=1` 时忽略 ASID；TLB 命中仍用当前上下文**重新执行** PTE 裁决。
4. **逐页裁决顺序**：V（无效按访存类报 PIL/PIS/PIF）→ PLV/RPLV
   （`RPLV=0` 时 `currentPlv <= pte.plv` 放行；`RPLV=1` 时必须相等，
   因此 PLV0 访问 PLV3 RPLV 页被 `PPI` 阻断）→ store 的 D 检查（PME）
   → load 的 NR（PNR）→ fetch 的 NX（PNX）。
5. **原子提交/回滚**：写访问逐段翻译、逐段经 `WriteJournal` 记录旧字节
   并落盘；任一段触发故障即 `rollback()` 逆序恢复本访问已写的全部字节，
   并累加 `rollbackCount()`。读/取指先翻译核验所有段再输出，故障时目标
   缓冲不被部分填充。
6. **结构拦截**：`FrameGuard` 注册物理帧区间，任一涉及大页的区间重叠即
   `HugeOverlap`，大页帧未按页大小对齐即 `HugeMisaligned`；页表槽位中大页叶
   与下级表指针冲突报 `TableConflict`；解析 HPA 超出后备内存报
   `PhysicalRange`。

## 目录结构

```
CMakeLists.txt                  # 静态库 la64_isol + 测试 + demo
include/la64_isol/
  types.hpp                     # 基础类型、AccessKind/Fault/AccessResult/CpuContext
  pte.hpp                       # LA64 PTE/TLBELO 位常量、编解码、RPLV 裁决、异常码
  csr.hpp                       # CsrFile（CRMD/GSTAT/ASID/DMW0-3）与 DmwWindow
  memory.hpp                    # 边界检查 Memory、WriteJournal、BumpAllocator、FrameGuard
  tlb.hpp                       # GID/ASID 标签 TLB
  pagetable.hpp                 # 四级页表 PageTable（4K/2M/1G 遍历与构建）
  engine.hpp                    # IsolationEngine 公共 API
src/engine.cpp                  # 流水线编排、两阶段翻译、事务回滚实现
tests/test_la64_isol.cpp        # 17 个测试用例 / 217 项 CHECK（内置零依赖测试框架）
examples/quickstart.cpp         # 宿主调用快速示例
```

## 构建与测试

需要 C++17 编译器（clang++/g++）与 CMake ≥ 3.16；**无任何第三方依赖**。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

也可以不使用 CMake 直接编译测试：

```bash
clang++ -std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror \
  -Iinclude tests/test_la64_isol.cpp src/engine.cpp -o la64_isol_tests
./la64_isol_tests
```

`ctest` 运行 `la64_isol_tests`，全部用例通过时退出码为 0。

## 快速使用

```cpp
#include "la64_isol/engine.hpp"
using namespace la64iso;

IsolationEngine engine(/*memoryBytes=*/64u << 20);

// 超管宿主上下文：PLV0；映射一个 PLV3 + RPLV=1 的用户页
engine.setPlv(0);
PteAttrs pte;
pte.plv = 3;
pte.rplv = true;   // 精确特权相等
pte.dirty = true;
engine.mapPrimary(0x0010'0000ULL, 0x0020'0000ULL, pte);

u8 data = 0x5A;
AccessResult r = engine.write(0x0010'0000ULL, &data, 1);
if (!r.ok && r.fault.kind == FaultKind::Ppi) {
    // PLV0 -> PLV3 RPLV 页被阻断；跨页写已自动回滚
}
```

客户机两阶段 + DMW 强制二阶段：

```cpp
engine.setPlv(3);
engine.setGuest(/*guest=*/true, /*gid=*/1);          // GSTAT.PGM=1, GID=1
engine.setDmw(0, (9ULL << 60) | (1ULL << 3));        // VSEG=9, 仅 PLV3
PteAttrs stage2;
stage2.plv = 3;
stage2.dirty = true;
engine.mapStage2(1, 0x0040'0000ULL, 0x0050'0000ULL, stage2);  // GPA 0x400000 -> HPA 0x500000
engine.write(0x9000'0000'0040'0000ULL, &data, 1);    // DMW 命中仍过 stage-2
```

宿主也可用显式上下文调用，便于服务器侧代表任意客户/特权态执行核验：

```cpp
CpuContext ctx{/*plv=*/0, /*pgm=*/false, /*gid=*/0, /*asid=*/0};
engine.access(ctx, AccessKind::Store, va, buffer, len);
```

## 测试覆盖

`tests/test_la64_isol.cpp` 共 17 个用例，重点包括：

- `test_rplv_blocks_plv0_to_plv3`：RPLV=1 下 PLV0 写/读 PLV3 页均得 `PPI/ecode15`，
  字节不落盘；PLV3 精确匹配放行；RPLV=0 时 PLV0 可访问 PLV3（对照）。
- `test_cross_page_write_rollback_on_invalid_page`：`0x100FF9` 起 8 字节跨
  4K 页，第二页 V=0 报 `PIS`，第一页已写 7 字节经日志回滚为原值；补映射后
  提交并回读一致。
- `test_cross_page_rollback_on_rplv_violation`：跨页第二页为 PLV3 RPLV，
  PLV0 访问报 `PPI` 且首页回滚。
- 七类异常逐一映射：未映射读/写/取指 → PIL/PIS/PIF；D=0 写 → PME；
  NR 读 → PNR；NX 取指 → PNX。
- `test_cross_gid_alias_blocked`：GID1 的 DMW+stage2 翻译缓存后切换 GID2，
  TLB GID 标签拒绝别名（计数增加），GID2 无表时 PIS，补表后写入独立 HPA。
- `test_huge_pages_and_frame_overlap`：2M 大页翻译与页内跨 4K 访问正确；
  4K 落入 2M 帧、相同大页重复注册、1G 覆盖 2M 均报 `FrameOverlap`；
  未对齐大帧报 `BadAlignment`；不相交大页放行。
- 另有 PTE 位编解码真实性、DMW 解析/PLV 门控、主机 DMW 直通、TLB
  GID/ASID/G 标签与失效、TLB 命中重裁权限、完整 GVA→GPA→HPA、
  客户机 DMW 强制 stage-2、64 位回绕、日志回滚原语、显式上下文与
  PhysicalRange 等用例。

该测试在 `-Wall -Wextra -Wpedantic -Wshadow -Werror` 下编译干净，
并在 ASan+UBSan 下运行无诊断。

## 模型边界

本引擎是**访存隔离/地址翻译语义模型与可嵌入核验库**，不是完整 CPU 模拟器：
不执行指令、不建模中断/异常注入栈与缓存时序；地址宽度按 64 位字与
`PALEN=48` 物理位宽建模；页表为 4 级、每级 9 索引（PGD/PUD/PMD/PTE），
叶大小支持 4K/2M/1G；MAT 仅解析存储不产生缓存行为。所有策略集中在
`include/la64_isol/` 与 `src/engine.cpp`，可直接裁剪或接入真实服务器的
CSR 快照与内存后端。
