# Kueue-style Multi-dimensional Quota Engine

零运行时依赖的 TypeScript 配额、借用、公平共享与回收抢占引擎，面向多租户批量计算控制面。支持多级 `Cohort`、每队列 CPU/Memory/GPU 等多维 `nominalQuota`、`borrowingLimit`、`lendingLimit`，以及 `reclaimWithinCohort` / `withinClusterQueue` 抢占策略。

## 特性

- **多维独立核算**：每个资源维度分别计算超名义借用需求与可出借额度，作业必须在所有请求维度同时通过后才原子准入。
- **双重边界**：同时强制目标队列的 `used + request <= nominalQuota + borrowingLimit`，以及每个出借队列的 `min(空闲名义量, lendingLimit)`。
- **精确 Cohort 账本**：使用内建最大流验证“所有借用队列的超出名义需求都能由其他队列的可出借额度覆盖”，避免简单求和导致的出借额度重复使用。
- **多级 Cohort**：子 Cohort 逐级聚合到根共享域；同一根下的队列可跨层借用，树结构与聚合容量可查询。
- **DRF 公平排序**：高优先级优先；同优先级按主导资源份额（`max(resourceUsage / nominalQuota)`）由低到高准入。
- **最小回收抢占**：只从在对应资源维度实际超名义使用的兄弟队列选择作业；按最小作业数搜索，同优先级优先选择借用份额更高的队列中最晚准入的作业。
- **热变更安全**：下调 `nominalQuota` 不驱逐运行中作业，立即冻结该队列新增借入，并实时重算借用/出借账本；`allowBorrowing()` 可显式解冻。

## 快速开始

```ts
import { QuotaEngine } from "./dist/index.js";

const engine = new QuotaEngine({
  cohorts: [
    { name: "root" },
    { name: "team-a", parent: "root" },
    { name: "team-b", parent: "root" },
  ],
  clusterQueues: [
    {
      name: "A",
      cohort: "team-a",
      nominalQuota: { cpu: 100, memory: 200, gpu: 4 },
      lendingLimit: { cpu: 40, memory: 100, gpu: 2 },
    },
    {
      name: "B",
      cohort: "team-b",
      nominalQuota: { cpu: 100, memory: 200, gpu: 4 },
      borrowingLimit: { cpu: 40, memory: 100, gpu: 2 },
      preemption: {
        reclaimWithinCohort: "LowerPriority",
        withinClusterQueue: "LowerPriority",
      },
    },
  ],
});

const admitted = engine.submit({
  id: "train-1",
  clusterQueue: "B",
  priority: 10,
  requests: { cpu: 120, memory: 250, gpu: 5 },
});

console.log(admitted.status);        // "admitted"
console.log(admitted.victims);       // 被回收的作业（没有则为空）
console.log(engine.getClusterQueue("B"));
console.log(engine.getLendingLedger());
```

作业也可以使用 `queue` 而不是 `clusterQueue`。资源名大小写不敏感，`mem`/`ram` 归一化为 `memory`，`nvidia.com/gpu` 归一化为 `gpu`。数值可使用 number、纯数字字符串，或 `500m`、`512Mi`、`4Gi` 等常见 Kubernetes 数量单位。

## 准入不变量

对作业请求的每个资源维度 `r`：

1. `used(target, r) + request(r) <= nominal(target, r) + borrowingLimit(target, r)`。
2. 目标队列借用需求为 `max(0, used - nominal)`。
3. 其他队列的可出借容量为 `min(max(0, nominal - used), lendingLimit)`。
4. 存在一个出借分配，使目标队列及其他借用队列的全部借用需求都得到满足；队列不能向自己出借。
5. 作业的所有请求维度同时满足 1-4，才写入运行态；任一失败都不会改变使用量。

规则 4 由逐资源最大流求解，因此多个队列竞争同一个出借队列的有限 `lendingLimit` 时不会超借。

## 抢占语义

默认抢占策略为：

```ts
preemption: {
  reclaimWithinCohort: "LowerPriority",
  withinClusterQueue: "LowerPriority",
}
```

策略值：

- `Never`：不抢占。
- `LowerPriority`：只抢占优先级严格更低的作业。
- `Any`：允许抢占任意优先级作业。

`reclaimWithinCohort` 的兄弟队列候选必须在该作业请求且当前受阻的资源维度上满足 `used > nominalQuota`。因此 GPU 借用但 CPU 未借用的队列，不会因为 CPU 回收需求而被驱逐 CPU 作业；完全未借用的队列永远不作为 Cohort 回收候选。

求解器按最少作业数递增搜索候选组合，并在同等数量下按以下顺序选择：

1. 作业优先级更低；
2. 所在队列的 DRF 份额更高；
3. 准入序号更新；
4. 作业自身 DRF 份额更高。

找到计划后会再次验证：驱逐后目标作业的全部资源维度立即满足准入不变量。

## 待准入排序

`enqueue()` / `submit({ schedule: false })` 只入队。`schedule()` / `reconcile()` / `admitPending()` 处理待准入作业：

1. 优先级从高到低；
2. 同优先级按 DRF 主导份额从低到高；
3. 再按提交顺序 FIFO；
4. 最后按作业 ID 稳定排序。

调度过程中每次准入后都会重新评估后续作业，因此份额会动态更新。

## 热配额变更

```ts
engine.updateClusterQueue("A", {
  nominalQuota: { cpu: 60, memory: 120, gpu: 2 },
});

// 也可使用专用方法
engine.setNominalQuota("A", { cpu: 50, memory: 100, gpu: 2 });
```

下调任一声明资源会：

- 保留所有已准入作业，不触发强制驱逐；
- 设置 `queue.borrowingFrozen = true`，后续需要新增借入的作业会被拒绝；
- 允许继续使用本队列尚未使用的名义配额；
- 立即重算 `borrowed`、`lendingAvailable` 与 `lendingLedger`。

冻结不会因后续上调配额自动解除，避免控制面抖动期间意外恢复借用。需要时显式调用：

```ts
engine.allowBorrowing("A");
```

## 主要 API

构造与配置：

- `new QuotaEngine(options)` / `createQuotaEngine(options)` / `createEngine(options)`
- `addCohort(name, parent?)`、`addClusterQueue(config)`、`addQueue(config)`
- `updateClusterQueue(name, patch)`、`setNominalQuota()`、`setBorrowingLimit()`、`setLendingLimit()`

作业：

- `enqueue(spec)`：仅入队
- `submit(spec, options?)` / `submitWorkload()` / `submitJob()`：默认入队并调度
- `canAdmit(spec)` / `previewAdmission(spec)`：纯查询准入结果
- `findPreemptionPlan(spec)` / `planPreemption(spec)`：只生成计划，不修改状态
- `schedule()` / `reconcile()` / `admitPending()`：调度待准入作业
- `completeWorkload(id)`、`evictWorkload(id, reason)`

查询：

- `getClusterQueue(name)` / `getQueue(name)`：使用量、借用量、剩余可出借量、冻结状态
- `listClusterQueues()`：全部队列视图
- `getLendingLedger()`：按资源列出的 `lender -> borrower` 原子分配
- `getCohortTree()`：多级 Cohort 聚合树
- `snapshot()`：一次性完整快照
- `getPendingWorkloads()`：当前按调度顺序排列的待准入作业

`WorkloadStatus` 为 `pending | admitted | evicted | completed`。准入失败不会被静默丢弃，而是保留为 `pending`，等待后续容量释放或下一次调度。

## 构建与测试

```bash
npm run build
npm test
npm run typecheck
```

`src/` 是 TypeScript 源，`dist/` 是可直接被 Node ESM 导入的 JavaScript 与声明文件。运行时无第三方依赖。
