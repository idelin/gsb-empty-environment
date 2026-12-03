# rme_gpt 设计与核验规则说明

本文档说明 `rme_gpt` 对 ARM RME GPT 架构的建模方式、核心不变量以及核验算法。
实现以 `include/rme_gpt/rme_gpt.hpp` 为唯一公共 C++ 接口，`src/rme_gpt.cpp` 为
核验引擎。

## 1. 架构事实（建模依据）

ARM RME（FEAT_RME，DDI 0615 增补）通过 Granule Protection Table 对物理地址空间
施加 Granule Protection Check：每次访存按当前安全状态与颗粒的 GPI（Granule
Protection Indicator）判定是否允许。

- `GPCCR_EL3.PGS` 选择物理颗粒大小：4 KiB / 16 KiB / 64 KiB。
- `GPCCR_EL3.L0GPTSZ` 广告每个 L0 表项保护的低地址位数，取值对应
  1 GiB（30 bit）、16 GiB（34 bit）、64 GiB（36 bit）、512 GiB（39 bit）。
- `GPCCR_EL3.PPS` 给出受保护物理地址规模（4 GiB … 256 TiB … 4 PiB）。
- GPT 为两级结构：
  - **L0 块描述符**：一个 L0 表项直接描述整个 L0 区域，区域内所有颗粒共享一个
    GPI（粗粒度大页映射）；
  - **L0 表描述符**：指向一张 L1 表；L1 表项按 PGS 颗粒逐粒给出 GPI
    （细粒度页映射）。
- GPI 为 2 bit，线编码在本库描述符编解码中采用架构顺序：
  `GPI_NS=0b00`、`GPI_SECURE=0b01`、`GPI_ROOT=0b10`、`GPI_REALM=0b11`。
- GPT 自身的 L0/L1 表内存必须位于 `GPI_ROOT` 的 PAS；L1 表按其表大小对齐。

> 说明：本库是**配置核验器**，使用与架构语义一致的逻辑模型（每个 L1 叶项对应一个
> PGS 颗粒），不逐位复刻特定实现的表内打包与遍历时序；原始 64 位描述符编解码
> 提供 RME 风格布局以便与固件已有表项互操作/交叉校验。

## 2. 核心安全不变量

**唯一性不变量**：对受保护空间内的任意物理颗粒 `g`，所有生效叶描述符中至多有一个
描述符覆盖 `g`，且该描述符给出唯一的 PAS 属主。

破坏该不变量的典型途径（本库全部检测）：

1. 两个同级细粒度映射区间相交且 PAS 不同 → `domain-overlap`。
2. L0 块（单位 = L0 区域）与 L1 页（单位 = PGS）覆盖同一颗粒：
   - PAS 不同 → `cross-level-alias`（大页/小页跨域别名，最危险）；
   - PAS 相同 → `hierarchy-conflict`（硬件上同一 L0 槽不能同时是块和表）。
3. 同一 PAS 的重复覆盖 → `duplicate-mapping`（严格策略为错误，宽松策略降为警告）。
4. 别名区间上属性（内存类型/读写/可执行/共享）不一致 → `attribute-conflict`；
   单映射违反属性策略（Device+可执行）→ `attribute-policy-violation`。
5. GPT 表内存区间无 Root 映射覆盖，或被非 Root 区间相交 →
   `table-memory-violation`（防止表被低安全域改写/别名）。
6. 结构缺陷：L0 表描述符引用不存在的 L1、L1 为空/未对齐/索引超出每区域颗粒数、
   同一张 L1 被多个 L0 槽共享或两个 L1 基址相同、原始描述符字与模型字段不符。
7. 几何/边界/对齐：PPS < L0 区域、映射未按单位对齐、超出 PPS、零长度/溢出。
8. 调用授权：监控门按 `Principal` 与 `Policy::allowed_pas` 判定调用方是否可编程
   目标 PAS；默认仅 `MonitorEl3` 可写全部 PAS。

警告级问题（不阻断，但建议处理）：重复覆盖在宽松策略下、PPS 内存在未覆盖颗粒
（`check_full_coverage` 开启时）、空配置。

## 3. 核验算法

### 3.1 区间展开

- `Plan`（区间模型）：每个 `Region` 按 `level` 确定对齐单位
  （`L0Block → L0GPTSZ`，`L1Page/Auto → PGS`），生成 `CoverageItem{base,end,
  pas,attrs,level,unit,location}`。
- `TableImage`（表镜像模型）：按 L0 索引 `i` 得到区域
  `[i·L0GPTSZ, (i+1)·L0GPTSZ)`；块槽直接生成一个 L0 覆盖项；表槽遍历其 L1 叶项，
  叶项 `k` 对应颗粒 `区域基址 + k·PGS`。同时自动导出 L0/L1 表内存区间用于
  Root 驻留检查。

### 3.2 扫描与冲突对

覆盖项按 `(base, end)` 排序后，对每个 `i` 向后扫描所有满足
`items[j].base < items[i].end` 的 `j`（排序保证此后的项不可能与 `i` 相交）。
对每对相交区间计算交段 `[lo,hi)`，报告地址向下/向上对齐到 PGS 颗粒，然后：

- 比较 PAS → 选择 `cross-level-alias` / `domain-overlap` / `hierarchy-conflict`
  / `duplicate-mapping`；
- 比较 `MappingAttrs` → 追加 `attribute-conflict`；
- 记录双方 `location` 与 PAS 对，形成可审计 `Issue`。

复杂度：排序 O(N log N)，配对扫描 O(N + K)，K 为相交对数；不分配 PPS 位图，
因此可处理 256 TiB 级地址空间与大型配置。

### 3.3 表内存驻留

对每个 GPT 表区间 `[tb,te)`，收集所有与之相交的覆盖项：

- 无覆盖 → 表页未被任何 GPT 映射（违反 Root 驻留）；
- 存在非 Root 覆盖 → 表内存被低安全域别名；
- 全部为 Root → 通过。

### 3.4 监控门事务

`MonitorGate` 持有已提交 `Plan`：

- `activate(candidate)`：对完整候选执行 `verify_activation`（全量规则 + 调用授权），
  通过后调用 `CommitSink`； sink 成功才替换已提交配置。
- `submit(request)`：构造 `candidate = committed + request`，执行
  `verify_submission`（含对该请求的授权）；通过后提交；任何失败都保持旧配置。

这保证“配置生效前阻断”，且核验与提交之间不存在部分更新。

## 4. 嵌入方式

- **C++17**：链接 `rme_gpt` 静态库，包含 `rme_gpt/rme_gpt.hpp`；核心路径
  不抛异常，错误全部经 `Report/Issue` 返回。
- **C 固件**：包含 `rme_gpt/rme_gpt_c.h`，使用
  `rme_gpt_verifier_create / rme_gpt_verify_mappings / rme_gpt_report_free`；
  报告中的 `code` 与 C++ `IssueCode` 数值一致，可直接映射固件日志/故障码。
- **离线工具链**：`rme_gpt_check` 读取行式配置，可在固件构建流程或 CI 中对
  GPT 布局文件做门禁（退出码 0/1/2）。

## 5. 测试矩阵

`tests/rme_gpt_tests.cpp` 覆盖：几何/解析/编解码、合法四域基线、域重叠、
跨级别别名、同 PAS 层级冲突、重复覆盖策略、对齐/越界/零长/几何错误、属性冲突与
Device-XN、表 Root 驻留、结构化表合法遍历与五类结构错误、原始字一致性、
授权策略、监控门拒绝/提交/sink 失败回滚、覆盖率检查、报告文本与代码名。

`tests/c_api_smoke.c` 以纯 C 验证 ABI；`tests/fixtures/` 与
`tests/run_cli_tests.sh` 验证 CLI 退出码与诊断内容；
`examples/firmware_monitor.cpp` 端到端演示三次攻击/越权被阻断与一次合法变更。
