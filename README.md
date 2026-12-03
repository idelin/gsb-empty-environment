# fdp_sim — C++17 NVMe 2.0 Flexible Data Placement 写隔离仿真与 WAF 评估库

仅依赖 C++17 标准库的可嵌入存储引擎驱动层库，仿真 NVMe 2.0 FDP（Flexible
Data Placement）的核心数据通路与 GC 行为，并给出**设备级精确 Write
Amplification Factor（WAF）**计量。所有翻译单元均以
`-Wall -Wextra -Wconversion -Werror -Wpedantic` 干净构建。

## 模型与语义

- **Placement Identifier (PID)**：主机每次写入携带的 16 位标识；未在配置中
  注册（或为保留值 `0xFFFF`）的 PID 被拒绝，返回 `Status::InvalidPlacementId`，
  不计入任何映射或主机写计数。
- **Reclaim Unit Handle (RUH)**：PID → RUH 的绑定，每个 RUH 属于一个
  Reclaim Group，并具有两类 NVMe FDP 句柄语义：
  - `Isolation::PersistentlyIsolated`（PI，持久隔离）：GC 搬迁时有效块始终
    写回本 RUH 自己的隔离目标 RU 谱系（per-RUH 写指针），**绝不与其他 RUH
    的温/冷流共址**；库的 `AuditReport` 对该不变量做逐槽校验。
  - `Isolation::InitiallyIsolated`（II，初始隔离）：主机写入时各 RUH 各自
    追加到独立 RU；GC 时按 NVMe 规范允许把同组 II 句柄的搬迁副本合并到该 RG
    的共享迁移 RU（shared GC target）。将 `FdpConfig::ii_shared_relocation`
    置为 `false` 可切换为“所有句柄都严格写回本 RUH”的最强隔离策略。
- **Reclaim Group (RG) / Reclaim Unit (RU)**：可配置多个 RG，每 RG 含
  `rus_per_group` 个等容量 RU；全局 RU id 为 `rg * rus_per_group + local`。
  RU 为追加写的擦除单元，维护 `used / valid_blocks / invalid_blocks` 计数、
  擦除次数与累计搬迁块数。
- **LBA → 物理映射**：`unordered_map<Lba, PhysicalLocation{RG, RU, offset}>`，
  每个物理槽记录所属 RUH 来源（provenance），支持双向一致性审计。
- **动态切换**：当前 RUH 的 active RU 写满后封存为 `Closed`，按最低 id 分配
  新 RU；RU 池耗尽时在**同一 RG** 内选择 `invalid_blocks` 最多的 `Closed` RU
  （平局依次比较 `used`、RU id）作为 GC 受害者。
- **GC 搬迁**：扫描受害者全部有效块，按句柄语义路由到 PI 本句柄目标或 II 共享
  目标，逐块追加并更新映射；受害者逻辑擦除后回到 `Free` 池。调度器为迭代式
  队列驱动（无递归重入），并设每队列步数上限作为病态过订阅配置的安全闸。
- **I/O Management Send**：`FdpDevice::io_management_send(
  IoMgmtAction::ReclaimUnitHandleUpdate, ruh_ids)` 建模 RUHU 命令，显式封存
  当前 RU 并重映射到新 RU（空列表表示全部 RUH），返回每个句柄的 old/new RU。
  另有 `gc_once(rg)` / `gc_all()` 显式回收与完整状态快照
  （`ru_status*` / `ruh_status*` / `rg_status*`）。
- **WAF**：`WafReport{host_blocks, device_blocks, gc_relocated_blocks,
  gc_cycles, waf, waf_numerator, waf_denominator, ...}`，其中
  `WAF = device_blocks / host_blocks`，设备写计数 = 主机编程块 + GC 搬迁块，
  全部为整数精确记账，浮点比值仅用于展示。

## 目录

```
include/fdp/fdp.hpp        公共 API（PIMPL，值类型/报告/枚举）
src/fdp.cpp                引擎实现（路由、映射、分配、GC、RUHU、WAF、审计）
tests/test_fdp.cpp         无外部框架的断言测试与 CTest 入口（21k+ 检查）
examples/waf_compare.cpp   冷热混写 vs FDP 隔离写 WAF 对比演示（自带自检）
CMakeLists.txt             静态库 fdp_sim + fdp_tests + fdp_demo + ctest
Makefile                   等价的严格标志命令行构建（make test / make demo）
```

## 构建与验证

CMake（推荐）：

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
./build/fdp_demo
```

Make（直接使用题目指定的严格标志）：

```bash
make test     # 以 -Wall -Wextra -Wconversion -Werror -Wpedantic 构建并运行测试
make demo     # 构建并运行 WAF 对比演示
```

库本身是静态库 `fdp_sim`，嵌入时把 `include/` 加入头文件搜索路径并链接
`libfdp_sim.a`（或 CMake `target_link_libraries(app PRIVATE fdp_sim)`）。

## 快速上手

```cpp
#include "fdp/fdp.hpp"
using namespace fdp;

FdpConfig cfg;
cfg.ru_capacity_blocks = 64;
cfg.rus_per_group = 8;
cfg.group_count = 2;
cfg.ruhs = {
    {0, /*pid=*/10, /*rg=*/0, Isolation::PersistentlyIsolated, "hot"},
    {1, /*pid=*/20, /*rg=*/0, Isolation::PersistentlyIsolated, "cold"},
    {2, /*pid=*/30, /*rg=*/1, Isolation::InitiallyIsolated,     "warm"},
};

FdpDevice dev(cfg);
dev.write_range(0, 20, 1024);   // 冷数据 -> RUH1 -> RG0 隔离 RU 谱系
dev.write(4096, 10);             // 热覆盖 -> RUH0

if (dev.write(1, 999).status == Status::InvalidPlacementId) { /* 非法 PID */ }

dev.ruh_update({0});             // I/O Management Send: 显式句柄重映射
dev.gc_once(0);                  // 同组最严重无效 RU 优先回收

WafReport waf = dev.waf_report();
// waf.waf == waf.waf_numerator / waf.waf_denominator
AuditReport audit = dev.audit(); // 映射双向一致 + PI 不混写不变量
```

## 精确验证结果

`examples/waf_compare.cpp` 与 `tests/test_fdp.cpp::test_waf_comparison_exact`
使用同一组确定性负载（C=4 块/RU，R=4 RU/RG；8 个只写一次的冷 LBA 穿插在
2 个热 LBA 的 24 轮覆盖中；主机写均为 **58 块**）：

| 模式 | 主机块 | 设备块 | GC 搬迁 | GC 轮次 | 精确 WAF |
| --- | ---: | ---: | ---: | ---: | ---: |
| 冷热混写（单一 PID/RUH） | 58 | 100 | 42 | 21 | `100/58 = 50/29 ≈ 1.7241` |
| FDP 隔离（冷 PID20/热 PID10，均 PI，同 RG） | 58 | 58 | 0 | 11 | `58/58 = 1.0000` |

混写模式下冷块与热代际共驻 RU（例如 LBA0 与热 LBA8 同在 RU0），贪心 GC
反复搬迁仍有效的冷块，产生 42 次额外设备写；FDP 模式下冷流独占 RU
（invalid=0，从不成为受害者），热流 RU 虽经历 11 轮回收但受害者均为全失效
热 RU（0 块搬迁），WAF 严格等于 1.0。测试还断言 FDP 中每个冷 LBA 仅位于
RUH0 拥有的 RU、每个热 LBA 仅位于 RUH1 拥有的 RU，`audit()` 全部通过。

其余覆盖：配置校验（重复 PID/RUH、非法 RG、保留 ID、冗余下限）、LBA→
`(RG,RU,offset)` 精确位置与每 RU 有效/失效计数、满 RU 动态切换、手工
可推演的“最严重无效优先 + PI 写回本句柄”GC 序列（`16/12` WAF）、
RUHU 重映射与未知 RUH/非法 action 错误、II 合并 vs PI 保持隔离的对照、
双 RG 互不干扰、非法 PID 拒绝计数与事件、80 个随机种子 ×150 操作的压力
不变量测试（每次操作后审计）。

## 精度验证方法

除 C++ 断言外，GC/调度策略另有一份独立 Python 参考模型（同语义、不同实现），
通过脚本化操作序列对 C++ 回放器做逐行快照差分：标定场景（含上表）与
240 个随机合法脚本的 `COUNTERS / LOC / RU / RUH / RG / AUDIT` 输出完全一致；
测试套件另在 `-fsanitize=address,undefined` 下运行无任何报告。

## 适用边界

本库是驱动层**行为与计量仿真**，时间/延迟、NAND 物理参数与命令编码位域不在
建模范围；块为最小记账单位（`block_size_bytes` 仅用于字节换算）。配置需为
工作集提供合理 RU 冗余（校验要求每 RG `R >= RUH 数 + 1 (+1 共享 II 目标)`）；
若构造超过物理容量的极端过订阅/高频密封序列，调度器会在步数上限处返回
`Status::InternalLimit` 而非挂起，调用方应将其视为资源配置错误。
