# cgl — 多流捕获 / 传递归约 / 条件计算图执行库

零外部依赖的 C++17 header-only 库，复刻 CUDA Graph / HIP Graph 风格的多异步流
Stream Capture、DAG 编译、条件子图执行与执行体热更新能力。仅使用 C++ 标准库。

## 构建与测试

要求编译器支持 C++17，编译选项固定为
`-std=c++17 -Wall -Wextra -Wconversion -Werror`（零告警）。

```bash
make test        # 构建并运行全部 32 个验收测试
make demo        # 端到端示例

# 或使用 CMake
cmake -S . -B build && cmake --build build
ctest --test-dir build --output-on-failure
```

## 模块结构

| 头文件 | 职责 |
| --- | --- |
| `include/cgl/types.h` | 节点 / 图 / 描述符 / 状态码等核心值类型 |
| `include/cgl/graph_ops.h` | 有序去重边集合、深拷贝（含条件子图） |
| `include/cgl/capture.h` | 多流 `BeginCapture`/`EndCapture`、`LaunchKernel`/`Memcpy`/`EventRecord`/`StreamWaitEvent`、IF/WHILE 捕获帧、环路与悬空分叉校验 |
| `include/cgl/algorithm.h` | 拓扑排序、可达性、精确传递归约、二分匹配最小链覆盖、最小流/事件编译 |
| `include/cgl/executor.h` | 多线程协作式执行器、IF/WHILE 屏障、迭代上限、因果时钟校验 |
| `include/cgl/update.h` | `GraphExecUpdate` 同构热更新与精确拓扑差异诊断 |

## 关键语义

### 1. 多流捕获与依赖图重建

- **同流串行**：同一 `Stream` 上依次发射的节点自动建立串行边。
- **跨流事件依赖**：`EventRecord` 生成记录节点并把 `Event` 绑定到该节点；
  同一 `Event` 可被多次 `Record`，绑定关系被覆写。`StreamWaitEvent` 总是解析到
  **最近一次** `Record` 的节点（测试 `event_rebind_overwrite_semantics` 验证）。
  等待发射一个显式 `EventWait` 标记节点，只门控其后发射的工作，符合驱动语义。
- **未汇合分叉拒绝**：每个捕获帧（含条件子图帧）结束时，从根流节点做可达性遍历，
  任何不可达的流节点判定为悬空分叉流，返回 `DANGLING_FORK_STREAM`
  （测试 `dangling_fork_stream_rejected`、`conditional_body_dangling_fork_rejected`）。
- **环路检测**：每条边插入前做增量可达性检查，若新边形成回边立即返回
  `CYCLE_DETECTED`；编译/执行入口另有 Kahn 拓扑排序兜底。

### 2. 传递归约与最小流 / 事件分配

`ReducedEdges` 对每个节点 `u` 依次展开其直接后继的可达集合，已被先前后继标记到的
后继必然存在替代路径，对应边被删除。

**可达性等价证明**：被删除的边 `u -> v` 满足存在另一直接后继 `w` 使
`w ->* v`，又因 `u -> w` 保留，故 `u ->* v` 仍然成立，可达性不丢失；归约只删边、
不加边，可达性也不会增加。因此归约前后任意两点可达性 100% 等价。

**边数最小性证明**：DAG 的传递归约唯一（Aho–Garey–Ullman 1972）。对归约图中的
任意保留边 `u -> v`，由于不存在其他 `u ->* v` 路径（否则该边会被算法删除），
删掉它会令 `v` 从 `u` 不可达。故每条边都不可或缺，边数严格最小。测试
`IsEdgeMinimal` 逐条删边验证，随机 DAG 属性测试（200 组）验证等价性与极小性。

**最小物理流**：DAG 的最小链覆盖数等于其宽度。`MinChainCover` 在可达关系二分图上
求最大匹配（Kuhn 增广路），链数 = 节点数 − 匹配数；每条链映射到一条物理流，
流数最少。**最少事件**：归约图上每条跨流边需要一次同步，同一源节点被多个目标流
等待时合并为单个 `Event` 记录原语，事件数 = 跨流边的不同源节点数。

### 3. IF / WHILE 条件子图与确定性执行

- 条件节点是**屏障节点**：其外层后继只在子图全部迭代排空后才入队。
- IF 谓词为假时跳过子图；WHILE 每次迭代重新求值，受 `maxIterations`（默认
  `2^20`）保护，超限返回 `ITERATION_LIMIT`，杜绝死循环。
- 执行器采用**协作式递归帧排空**：线程在等待嵌套帧时直接参与执行子帧任务，
  单工作线程下也不会死锁（回归测试 `single_worker_nested_conditionals_do_not_deadlock`）。
- 每个节点完成时发布单调逻辑时钟，并校验所有前驱时钟严格更早；就绪队列可随机洗牌，
  在任意交错调度下都满足全部因果依赖。已通过 ThreadSanitizer / AddressSanitizer /
  UBSan 与 20 次重复压力运行。

### 4. GraphExecUpdate 热更新

- 先按（类型、流、入/出度、邻接结构）做参数宽松的同构判定（签名剪枝 + 回溯求
  节点双射）。同构时仅刷新内核参数与 Memcpy 地址，零重建原地更新；条件子图体内的
  参数同样递归刷新。
- 节点数、节点类型、依赖边或条件子图拓扑变化时返回 `TOPOLOGY_CHANGED`，并在
  `UpdateResult.changes` 给出精确差异（`NodeAdded`/`NodeRemoved`/`NodeTypeChanged`/
  `EdgeAdded`/`EdgeRemoved`/`ConditionalBodyChanged`，含节点索引与边端点）。

## 状态码

`OK`、`INVALID_ARGUMENT`、`NOT_CAPTURING`、`EVENT_NOT_RECORDED`、
`CYCLE_DETECTED`、`DANGLING_FORK_STREAM`、`TOPOLOGY_CHANGED`、
`ITERATION_LIMIT`、`EXECUTOR_ERROR`。所有 API 以返回 `StatusError` 方式报错，
不抛异常。
