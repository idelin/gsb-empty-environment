# rme_gpt — ARM RME 多级颗粒保护表（GPT）核验库

`rme_gpt` 是一个可嵌入的 **C++17 核验库**（并附带稳定的 **C ABI** 与命令行工具），
用于在配置生效前校验 ARM RME（Realm Management Extension，FEAT_RME / DDI 0615）
多级颗粒保护表（Granule Protection Table, GPT）的正确性。它把 L0 块表与 L1 细粒度
页表建模为可执行的安全不变量检查器，在可信固件监控器（EL3）写入 GPT、使能 Granule
Protection Check 之前，阻断物理地址与 PAS 映射的唯一性破坏、跨安全域重叠、
大页/小页别名以及属性冲突。

> 任务规格：ARM RME 利用多级 GPT 为物理地址空间划分 Root、Realm、Secure 与
> Non-secure 四类隔离域（PAS），通过 L0 块表与 L1 细粒度页表协同约束内存访问归属。
> 核心安全机制是维护物理地址与 PAS 映射的唯一性，防止同一物理颗粒在不同级别表项或
> 大页与小页映射间产生跨安全域别名越权。本库以 C++17 交付并接入可信固件监控器调用，
> 在配置生效前阻断非法域重叠与属性冲突。

## 安全模型

- **四类 PAS / GPI**：`Root`（EL3 监控器/根固件）、`Secure`（安全世界）、
  `Realm`（领域世界/RMM）、`Non-secure`（普通世界）。
- **几何参数（对应 `GPCCR_EL3`）**：
  - 物理颗粒 `PGS`：`4 KiB` / `16 KiB` / `64 KiB`；
  - L0 区域 `L0GPTSZ`：每个 L0 表项覆盖 `1 GiB` / `16 GiB` / `64 GiB` / `512 GiB`；
  - 受保护物理地址规模 `PPS`。
- **两级表结构**：
  - L0 表项为**块描述符**时，整个 L0 区域归属单一 PAS（大页映射）；
  - L0 表项为**表描述符**时指向 L1 表，L1 表项按 PGS 颗粒逐粒指定 PAS（细粒度映射）。
- **核心不变量**：每个物理颗粒在任一时刻只能有一个有效的 PAS 属主。以下情形均判为
  致命错误并阻断提交：
  - 两个映射覆盖同一颗粒但 PAS 不同（`domain-overlap`）；
  - L0 块与 L1 页覆盖同一区域（大页/小页跨级别别名，`cross-level-alias` /
    `hierarchy-conflict`）；
  - 同一 PAS 的重复覆盖（`duplicate-mapping`，严格模式下为错误）；
  - 别名颗粒上的属性冲突（`attribute-conflict`）、Device 内存可执行等策略违规；
  - 对齐/越界/零长度、L1 表缺失/未对齐/索引越界、L1 表被多个 L0 槽共享等结构错误；
  - GPT 表自身内存未被 Root PAS 覆盖或被非 Root 映射别名（`table-memory-violation`，
    对应架构要求 L0/L1 表必须位于 `GPI_ROOT` 内存）；
  - 非监控器调用方越权编程 Root/Secure/Realm PAS（`authorization-denied`）。

## 目录结构

```
include/rme_gpt/rme_gpt.hpp      # C++17 公共 API（模型、校验器、监控门、描述符编解码）
include/rme_gpt/rme_gpt_c.h      # C11/C++ 通用 ABI（供 C 固件监控器调用）
src/rme_gpt.cpp                  # 核验引擎：区间扫描、冲突检测、结构化表遍历、监控门
src/rme_gpt_c.cpp                # C ABI 实现
tools/rme_gpt_check.cpp          # 命令行核验工具（读取行式 GPT 配置）
examples/firmware_monitor.cpp    # EL3 监控器接入示例（攻击被阻断的完整演示）
tests/rme_gpt_tests.cpp          # 17 组、130+ 断言的单元测试（无第三方框架）
tests/c_api_smoke.c              # 纯 C 消费者冒烟测试
tests/run_cli_tests.sh           # CLI 夹具测试脚本
tests/fixtures/*.conf            # 合法/非法配置样例
scripts/build.sh                 # 一键配置、构建、测试
docs/architecture.md             # 架构语义与核验规则设计说明
CMakeLists.txt                   # 静态库 + CLI + 示例 + CTest
```

## 构建与测试

需要 CMake ≥ 3.16 与支持 C++17 的编译器（AppleClang/Clang/GCC 均可）。

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

或直接：

```sh
scripts/build.sh build
```

CTest 包含四组测试：`unit_tests`（C++ 全量规则）、`c_api_smoke`（纯 C ABI）、
`cli_fixtures`（命令行正反例）、`monitor_example`（监控门集成演示）。

> macOS 最小命令行工具环境下 `/usr/bin/ar` 可能是失效的 xcode-select 垫片；
> `CMakeLists.txt` 会在 `project()` 前自动优先选用
> `/Library/Developer/CommandLineTools/usr/bin/ar`，`scripts/build.sh` 也会把
> CLT 的 `bin` 置于 `PATH` 最前。

安装为库（可选）：`cmake --install build` 会安装 `librme_gpt.a` 与
`include/rme_gpt/` 头文件。

## C++ API 快速上手

```cpp
#include "rme_gpt/rme_gpt.hpp"
using namespace rme_gpt;

Geometry geo;                       // 默认 4KiB 颗粒 / 1GiB L0 区域 / 256TiB PPS
geo.protected_bytes = 4ULL << 30;   // 4 GiB 受保护空间

Plan plan(geo);
// L0 槽 0：[0,1GiB) 整块归 Root（EL3 监控器与 GPT 表内存）
plan.add_map(0x00000000ULL, 0x40000000ULL, Pas::Root,
             MappingLevel::L0Block, MappingAttrs{}, "root-monitor-block");
plan.add_table_range(TableRange{0x00100000ULL, 0x00100000ULL, "gpt-tables"});
// L0 槽 2：L1 细粒度分配 Secure / Realm
plan.add_map(0x80000000ULL, 0x08000000ULL, Pas::Secure, MappingLevel::L1Page);
plan.add_map(0x88000000ULL, 0x08000000ULL, Pas::Realm,  MappingLevel::L1Page);

Report report = Verifier(Policy::rme_default()).verify(plan);
if (!report.ok()) {                 // 存在 Error 级问题：禁止生效
    std::cerr << report.format_text();
    return 1;
}
// 核验通过后，监控器才允许写 GPT 表项并使能 GPC。
```

### 接入可信固件监控器（提交门）

`MonitorGate` 把“核验 → 提交”做成事务：候选配置先过 `Verifier`，只有无 Error 时才
调用提交回调（真实固件中即写 L0/L1 描述符、维护 TLB/GPC、置位 `GPCCR_EL3`）；
拒绝或提交失败都保留上一份已提交配置。

```cpp
CommitSink sink = [](const Plan& candidate, std::string& err) {
    // 在此写入硬件 GPT 并执行必要的维护；失败返回 false。
    return true;
};
MonitorGate gate(geo, Policy::rme_default(), sink);

Decision boot = gate.activate(baseline, Principal::MonitorEl3);  // 启动期整表核验
if (!boot.accepted) { /* 阻断启动配置 */ }

Region req{0x80001000ULL, 0x1000ULL, Pas::Realm,
           MappingLevel::L1Page, {}, "realm-granule"};
Decision d = gate.submit(req, Principal::MonitorEl3);           // 运行期变更
if (!d.accepted) { /* d.report 含全部冲突原因，硬件表未被修改 */ }
```

`Policy` 可配置严格唯一性、对齐/边界/表 Root/Device-XN/授权开关，以及各调用主体
（`MonitorEl3`、`RootFirmware`、`SecureWorld`、`RealmManager`、
`NonSecureWorld`）允许编程的 PAS 集合。默认 RME 安全姿态：仅 EL3 监控器可写任意 PAS。

### 结构化表镜像核验

除区间模型 `Plan` 外，还可直接构造与硬件一致的 `TableImage`（`L0Slot` 块/表描述符 +
`L1Table` 颗粒项），`Verifier::verify(const TableImage&)` 会按 GPC 遍历方式展开并
检查结构（缺失 L1、对齐、重复表指针、原始描述符字与建模字段一致性等）：

```cpp
TableImage image;
image.geometry = geo;
image.l0_base = 0x00100000ULL;
image.l0_slots.resize(4);
image.l0_slots[0].kind = L0Slot::Kind::Block;
image.l0_slots[0].block_pas = Pas::Root;

L1Table l1;
l1.base = 0x00200000ULL;
l1.leaf.resize(16);
l1.leaf[0] = L1Leaf{Pas::Secure, {}};
image.l1_tables.push_back(l1);
image.l0_slots[1].kind = L0Slot::Kind::Table;
image.l0_slots[1].l1_index = 0;

Report report = Verifier().verify(image);
```

### 原始描述符编解码

库还提供 RME 风格 64 位描述符的编解码（类型字段 `[1:0]`、GPI 字段 `[3:2]`、
表基址 `[63:12]`），GPI 线编码为 `NS=0b00 / Secure=0b01 / Root=0b10 / Realm=0b11`：

```cpp
std::uint64_t word = descriptor::encode_l1_granule(Pas::Realm);
descriptor::Decoded decoded;
descriptor::decode(word, decoded);   // decoded.pas == Pas::Realm
```

## C ABI（C 固件监控器）

`include/rme_gpt/rme_gpt_c.h` 是纯 C11 接口，无异常、无 STL 暴露：

```c
#include "rme_gpt/rme_gpt_c.h"

rme_gpt_verifier_t* v = rme_gpt_verifier_create(
    4096, (uint64_t)1 << 30, (uint64_t)4 << 30);

rme_gpt_mapping_t maps[] = {
    {0x80000000ULL, 0x1000000ULL, RME_GPT_PAS_SECURE,
     RME_GPT_LEVEL_L1_PAGE, RME_GPT_MEM_NORMAL, RME_GPT_ACCESS_READ_WRITE,
     1, 1, "secure"},
    {0x80001000ULL, 0x1000ULL, RME_GPT_PAS_REALM,
     RME_GPT_LEVEL_L1_PAGE, RME_GPT_MEM_NORMAL, RME_GPT_ACCESS_READ_WRITE,
     1, 1, "realm"},
};
rme_gpt_report_t report;
rme_gpt_verify_mappings(v, maps, 2, &report);
if (!report.ok) {
    for (size_t i = 0; i < report.issue_count; ++i)
        printf("[%d] %s\n", report.issues[i].code, report.issues[i].message);
    rme_gpt_report_free(&report);
    return -1;  // 阻断 GPT 生效
}
rme_gpt_report_free(&report);
rme_gpt_verifier_destroy(v);
```

## 命令行工具

```sh
./build/rme_gpt_check tests/fixtures/valid.conf          # 退出码 0：通过
./build/rme_gpt_check tests/fixtures/cross_level.conf    # 退出码 1：阻断
printf 'map 0x0 0x1000 root\n' | ./build/rme_gpt_check - # 从 stdin 读取
./build/rme_gpt_check --brief tests/fixtures/alias_domain.conf
```

配置为行式格式（`#` 注释）：

```text
granule 4K                 # 4K | 16K | 64K
l0-region 1G               # 1G | 16G | 64G | 512G
protected 4G               # PPS
strict-uniqueness true     # 可选策略开关
enforce-table-root true
check-full-coverage false
table-memory 0x00100000 0x00100000 gpt-tables
map 0x00000000 0x40000000 root level=l0-block label=root-block
map 0x80000000 0x08000000 secure level=l1-page mem=normal access=rw exec=true
map 0x88000000 0x08000000 realm  level=l1-page
```

退出码：`0` 无 Error（可提交）；`1` 存在阻断问题；`2` 用法/解析错误。

## 诊断代码

| 代码 | 严重度 | 含义 |
| --- | --- | --- |
| `geometry-error` | Error | 几何参数不合法（如 PPS 小于 L0 区域） |
| `alignment-error` | Error | 基址/长度未按 PGS 或 L0 区域对齐 |
| `range-error` | Error/Warning | 映射超出 PPS 受保护范围 |
| `invalid-region` | Error | 零长度或地址溢出 |
| `domain-overlap` | Error | 同粒度下不同 PAS 覆盖同一颗粒（核心越权别名） |
| `cross-level-alias` | Error | L0 块与 L1 页/不同粒度跨级别别名且 PAS 不同 |
| `duplicate-mapping` | Error/Warning | 同一 PAS 的重复覆盖（严格策略下为错误） |
| `hierarchy-conflict` | Error | L0 块/表结构冲突或 L1 表被多个槽共享 |
| `structural-error` | Error | L1 缺失、未对齐、空表、索引越界 |
| `attribute-conflict` | Error | 重叠映射属性不一致 |
| `attribute-policy-violation` | Error | 如 Device 内存标记可执行 |
| `table-memory-violation` | Error | GPT 表内存未由 Root 独占覆盖 |
| `authorization-denied` | Error | 调用主体无权编程目标 PAS |
| `invalid-descriptor` | Error | 原始描述符字与建模字段/类型不一致 |
| `uncovered-granules` | Warning | PPS 内存在无表项覆盖的区间（可选检查） |
| `configuration-empty` | Warning | 配置为空 |
| `internal-error` | Error | 提交回调失败或门状态错误 |

每个 `Issue` 都携带稳定代码名、人类可读消息、冲突物理区间、涉及的两个 PAS 与
两个描述符位置（`where_a/where_b`），便于固件日志、审计与自动化判定。

## 设计要点

- **唯一性证明方式**：把所有叶描述符展开为 `[base,end)` 颗粒区间，按基址排序后
  线性扫描所有相交对，求交区间并对齐到颗粒，逐对判定 PAS/级别/属性冲突；复杂度
  约为 O(N log N + K)（K 为相交对数），不依赖动态分配物理地址位图，可处理任意大
  的 PPS。
- **固件友好**：核心 API 不抛异常、不使用 RTTI 之外的平台设施、仅依赖标准库；
  C ABI 使用定长消息缓冲与显式 `free`，可在 EL3/裸机环境移植（裁剪 STL 时可仅使用
  C ABI 与预编译静态库）。
- **纵深防御**：区间计划模型与结构化表镜像模型共用同一套冲突引擎；监控门保证
  “先核验、后提交、失败回滚状态”。
- 更详细的语义与规则推导见 `docs/architecture.md`。

## 验证状态

- `ctest` 全部通过：C++ 单元测试 130+ 断言覆盖全部问题代码路径与门事务；
  纯 C ABI 冒烟；5 个 CLI 夹具正反例；监控示例端到端演示。
- 构建开启 `-Wall -Wextra -Wpedantic -Wconversion`（库目标）且无警告。

## 非目标

本库是**配置核验与策略门**，不模拟 GPC 硬件访存检查时序、不实现 GPT 表项的实际
内存写入/缓存维护，也不替代 RMM/TF-A 的颗粒状态转换（GPI transition）流程；
原始描述符编解码采用与 RME 规范一致的语义布局，具体寄存器位域以目标实现的
`GPCCR_EL3`/`GPTBR_EL3` 为准。
