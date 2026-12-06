# Burroughs B6700/B7700 标签字隔离仲裁引擎

纯 C++17 标准库实现、header-only、可直接嵌入 B6700/B7700 仿真内核的
**标签字（tagged word）隔离仲裁引擎**。它由仿真内核的“访存执行子系统”
（字写/描述符访问/间接引用解析）与“过程调用子系统”（PCW 入口切换/帧返回）
调用，复刻 B6700 硬件标签保护的核心不变量：

- 每个 48 位内存字附带独立的 3 位硬件标签平面，标签不可被非特权指令伪造或改写；
- `DD`（数据描述符）的基址 + 长度对每次读写做整段界限核验，并校验驻留位/写位；
- `IRW`（地址对 `(level, displacement)`）经 `D0..D31` 显示寄存器解析，
  `SIRW`（stuffed，含栈号+绝对地址）只能命中当前 MSCW 链上的活动帧；
- `PCW` 必须标签正确、格式规范、在场、位于当前词法可见域、入口落在代码区且
  指向 tag-3 代码字，才允许受控进入并插入新 MSCW / 刷新显示寄存器；
- 任何拒绝都在**完整校验之后、提交之前**返回，内存（含标签位）、DD、`D0..D31`
  与 MSCW 链/栈顶保持不变（测试用全状态快照全等证明）。

## 任务规格（原始描述）

> Burroughs B6700/B7700 大型机为每个 48 位内存字附加 3 位硬件安全标签，严格区分
> 普通操作数、数据描述符（`DD`）、程序控制字（`PCW`）、间接引用字（`IRW`/`SIRW`）
> 与标记栈控制字（`MSCW`），并借助词法层显示寄存器（`D0`–`D31`）限制过程间的栈帧
> 可见域。采用纯 C++17 标准库编写可嵌入 B6700 仿真内核的标签字隔离仲裁引擎，由访存
> 执行与过程调用子系统调用，核心建模硬件标签不可伪造性检查、`DD` 基址与长度界限核验、
> `SIRW` 跨词法层引用约束以及 `PCW` 受控入口切换。当非特权指令试图改写字标签位、越过
> 描述符边界读写或借畸形控制字逃逸当前词法栈帧时，引擎须原子拒绝访问并维持栈与描述符
> 状态不变。

## 标签编码（沿用 B6500/B6700/B7700 史实）

数据位为 bit 0–47（bit 0 为最低位），标签是独立的 bit 48–50 平面。标签最低位
（tag 值的 bit0）即硬件“只读/控制”指示位：**奇数标签字由硬件/可信内核创建与使用，
用户级指令流不能创建或改写**。

| 标签 | 编码 | 字类 | 引擎中的区分方式 |
| --- | --- | --- | --- |
| 0 | `000` | 普通操作数 Data | 偶数用户数据平面，普通存储只改 48 数据位、标签保持 |
| 1 | `001` | IRW / SIRW | 数据 bit 47 为 stuffed 位：0=IRW 地址对 `(level[46:42], disp[0:19])`；1=SIRW `(stackId[46:42], absAddr[20:39])` |
| 3 | `011` | Code / MSCW / RCW / TOSCW | 2-bit subtype `[47:46]`：0=Code，1=MSCW，2=RCW，3=TOSCW；MSCW 含 `level[41:37]`、`link[0:19]`（前驱 MSCW）、`delta[20:35]`（帧长） |
| 5 | `101` | Data Descriptor DD（含 SD 族） | `P@47` 驻留、`W@46` 可写、`elemCode[37:36]`、`length[35:20]`（字数）、`base[19:0]` |
| 7 | `111` | Program Control Word PCW | `P@47`、`level[24:20]`（帧词法层）、`entry[19:0]`（入口/音节索引） |

> 位域打包是本引擎为可执行仲裁定义的规范化模型；字段语义（P/W、20 位基址、长度、
> `(level,displacement)` 地址对、MSCW 由 DF/link 链串联、D 寄存器指向 MSCW）均依据
> B6500/B6700 栈机制与 Handbook 资料建模。保留位非零一律视为畸形控制字。

## 目录结构

```
include/b6700.hpp            # 统一包含入口
include/b6700/types.hpp      # TagCode/WordClass/Privilege/DenyReason/Decision/Config
include/b6700/word.hpp       # TaggedWord(48+3) 与 DD/IRW/SIRW/PCW/MSCW 编解码、分类
include/b6700/memory.hpp     # TaggedMemory：标签平面 + 数据位/整字两条写通道 + 快照指纹
include/b6700/stack.hpp      # DisplayFile(D0..D31) + MarkStack(MSCW 链/帧区间/链遍历)
include/b6700/arbiter.hpp    # TagArbiter：全部仲裁规则与原子提交入口
tests/test_arbiter.cpp       # 437 项断言的综合测试（无第三方框架）
examples/demo.cpp            # 端到端攻击/放行演示
CMakeLists.txt               # INTERFACE 库 b6700_arbiter + b6700_tests + b6700_demo + CTest
```

## 构建与测试

```sh
cmake -S . -B "$TMPDIR/b6700-build" -DCMAKE_BUILD_TYPE=Release
cmake --build "$TMPDIR/b6700-build" -j4
ctest --test-dir "$TMPDIR/b6700-build" --output-on-failure
"$TMPDIR/b6700-build/b6700_tests"   # 直接运行测试
"$TMPDIR/b6700-build/b6700_demo"    # 端到端演示（全部安全检查通过时退出码 0）
```

仅需 C++17 标准库；不依赖网络或第三方包。测试还在
`-Wall -Wextra -Wpedantic -Wshadow -Werror -fsanitize=address,undefined`
下编译运行通过。

## 嵌入用法

```cpp
#include <b6700.hpp>
using namespace b6700;

TagArbiter arbiter(ArbiterConfig{/* memoryWords */ 1u << 16,
                                 /* stackBase  */ 0x1000,
                                 /* stackWords */ 0x2000,
                                 /* codeBase   */ 0x8000,
                                 /* codeWords  */ 0x1000,
                                 /* stackId    */ 7});

// 可信内核/硬件微码平面：放置带标签的控制字与描述符（唯一可写标签的通道）
arbiter.kernelDefineDd(0x4000, /*present=*/true, /*writable=*/true,
                       /*base=*/0x4100, /*length=*/16);
arbiter.kernelDefinePcw(0x1040, true, /*level=*/2, /*entry=*/0x8000);
arbiter.kernelDefineCode(0x8000);

// 访存执行子系统：非特权指令的标签写 / 数据存储
Decision d1 = arbiter.taggedWrite(0x6000, makePcw(true, 0, 0x8000),
                                   Privilege::User);   // -> TagForgeDenied
Decision d2 = arbiter.dataStore(0x1000, 0x1234, Privilege::User);
                                                     // -> ControlWordProtected

// DD 界限仲裁（整段先校验后写入，越界/只读原子拒绝）
Decision d3 = arbiter.descriptorWrite(
    {0x4000, /*index=*/13, /*count=*/4, AccessMode::Write, Privilege::User},
    {1, 2, 3, 4});                                      // -> DescriptorBounds

// 间接引用：IRW 经 D 寄存器；SIRW 校验栈号与活动 MSCW 链可见性
ReferenceResult ref;
Decision d4 = arbiter.resolveReference(0x1080, &ref);  // SIRW -> 0x1040 PCW

// 过程调用子系统：PCW 受控入口（校验通过才插入 MSCW、切换 D）
EntryResult entry;
Decision d5 = arbiter.enterViaPcw({0x1040, Privilege::User, /*frameWords=*/64},
                                   &entry);
arbiter.frameReturn();                                  // 返回并恢复 D/栈顶
```

所有方法返回 `Decision{allowed, reason, detail}`；`DenyReason` 枚举可直接映射到
仿真内核的 B6700 风格中断/故障处理。需要回滚边界时可用
`arbiter.snapshot()` / `arbiter.restore(snapshot)` 做全状态检查点。

## 安全策略矩阵

| 攻击/请求 | 仲裁规则 | 拒绝码 | 状态影响 |
| --- | --- | --- | --- |
| 非特权指令写标签位（整字 51 位通道） | `taggedWrite(..., User)` 一律拒绝 | `TagForgeDenied` | 无 |
| 普通数据存储改写 DD/PCW/MSCW/IRW（奇数标签目的字） | 目的标签为硬件控制标签即拒绝，数据通道只改 48 位 | `ControlWordProtected` | 无 |
| 把 tag-0 数据/伪造字当作 DD 使用 | 标签必须为 5 且保留位规范 | `TagMismatch` / `MalformedControlWord` | 无 |
| DD 访问 `[base+index, +count)` 超出 `[base, base+length)` | 整段 64 位溢出安全核验 | `DescriptorBounds` | 无（多字写先验后写） |
| 写 W=0 的 DD / P=0 的 DD / base+len 超出内存 | 写位/驻留/范围核验 | `DescriptorReadOnly` / `DescriptorNotPresent` / `DescriptorRangeInvalid` | 无 |
| IRW `(level,disp)` 的 D[level] 未装载或指向非活动/异层 MSCW | 显示槽 + 注册表 + 链遍历三重校验 | `DisplaySlotInvalid` / `FrameNotVisible` | 无 |
| SIRW 指向已退出帧（悬空）、任意数据区伪造标记、栈号不符 | 活动帧区间包含 + MSCW 链可达 + stackId 匹配 | `FrameNotVisible` / `StaleFrame*` / `StackMismatch` | 无 |
| 用 tag-0 伪造 PCW / 标签正确但位于可见域之外的 PCW 调入口 | 标签 7、规范格式、P、PCW 自身位于链上活动帧、入口在代码区且为 tag-3、栈空间 | `TagMismatch` / `PcwMalformed` / `PcwNotPresent` / `PcwEnvironmentNotVisible` / `PcwEntryOutOfRange` / `PcwEntryNotCode` / `StackOverflow` | 无 |
| 畸形 MSCW 链/注册表不一致时返回 | 头部 MSCW 标签+字段与注册表核对 | `MalformedControlWord` / `ChainCorrupt` | 无 |

> 注：`StaleFrame` 原因码保留给更细粒度的帧生命周期上报；当前实现中已提取帧的
> SIRW/IRW 命中统一以 `FrameNotVisible`（活动链不可达）拒绝，测试覆盖悬空帧场景。

## 测试覆盖

`tests/test_arbiter.cpp` 构建一个含持久 D[1] 字典帧、D[2] 外层帧、D[3] 当前帧的
真实词法栈场景（含全局 PCW、SIRW、IRW、可写/只读/畸形/越界/缺席 DD 与攻击字），
共 437 项断言，覆盖：

- 标签编码与分类、标签平面不可伪造、控制字数据写保护、内核唯一标签通道；
- DD 边界（首尾精确贴合、越界单字/多字、交叉写原子性、只读、错标签、保留位、
  范围溢出、P=0、请求参数错误）；
- IRW 经 D 寄存器解析到外层/全局帧、SIRW 跨层放行、悬空帧拒绝、异栈拒绝、
  伪造标记区拒绝、空显示槽/野位移/错标签拒绝；
- PCW 正常入口、MSCW/D 切换、返回恢复、同层递归的 D 保存恢复；
- 10 类畸形/逃逸 PCW 逐例 `snapshot()==before` 原子性断言；
- 混合攻击批次后全状态快照全等，以及 snapshot/restore 检查点回滚。

运行 `ctest` 或直接执行测试二进制即可复现；`examples/demo.cpp` 提供带中文/英文
决策输出的交互式叙事样例。
