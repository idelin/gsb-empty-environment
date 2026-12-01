# ddp_comm — C++17 集合通信调度与内存传输模拟库

面向分布式深度学习通信层的零外部依赖 C++17 库：在可注入的点对点通道抽象上，
实现 **Ring AllReduce（Reduce-Scatter + AllGather）**、**双二叉树（Double Binary
Tree）AllReduce** 与 **分层节点内 + 节点间（Hierarchical）AllReduce**，并提供
多线程通道仿真与单线程确定性通道仿真两套执行后端。

构建选项固定为 `-std=c++17 -Wall -Wextra -Wconversion -Werror -Wpedantic -Wshadow`，
仅依赖 C++17 标准库与 pthread。

## 能力清单

- 任意长度浮点张量：长度不要求被 Rank 数整除；余数分片（前 `L % N` 个分片各多 1
  个元素）与零长度张量均正确处理。
- 归约算子：`SUM`、`MAX`、`MIN`、`AVG`（AVG 以固定顺序浮点求和后乘以 `1/N`）。
- 固定 `chunk_size` 的微块切分与流水线调度：微块在环/树/分层拓扑上以流水线方式
  重叠传输与归约，传输次数随微块数线性增长。
- 严格收发配对：每条传输拥有全局唯一 `tag`，构造期校验 send/recv 端点、块与数量
  一一对应；通道按 FIFO tag 匹配，错配立即抛 `ScheduleError`。
- 有界通道缓冲仿真：每条有向边有字节数/消息数容量；支持 `halfDuplex` 每链路互斥
  序列化；紧缓冲（每边 1 条消息、容量=最大微块）下全部协议无死锁。
- 确定性归约顺序：Ring 按固定跳数顺序、二叉树按固定堆序子节点顺序归约；同一调度
  在确定性解释器重复运行、以及确定性后端与多线程后端之间输出**逐位一致**
  （`memcmp` 相等）。
- 故障传播：单 Rank 操作超时（`TimeoutError`）或外部 `abort()` 中断时，运行器捕获
  每个 Rank 的异常、中止共享通道并唤醒所有阻塞对端，全部工作线程干净 join，结果中
  每个 Rank 都有错误记录。
- 验证：37 个单元/集成测试（CTest）；另有 1792 组参数压力扫描（N=1..8、
  L=0..257 及非整除长度、chunk=1..超大、四种算子、三种协议、普通/紧缓冲）全部通过；
  完整测试套件经 ThreadSanitizer 全量运行无数据竞争。

## 目录结构

```
include/ddp_comm/
  types.hpp          错误类型、ReduceOp、ChannelStats
  partition.hpp      余数均衡分片 + chunk 微块规划、切分/组装
  reduction.hpp      确定性逐元素归约内核、全局参考归约、逐位/近似比较
  schedule.hpp       调度 IR（Instr/RankProgram/Schedule）、拓扑、协议构造器
  channel.hpp        IChannel 可注入抽象、AbortToken、BoundedSimChannel
  deterministic.hpp  单线程确定性 cooperative 解释器 + 轨迹 + 死锁检测
  runner.hpp         多线程执行器（每 Rank 一个 OS 线程）
  collective.hpp     高层门面 runCollective()
  ddp_comm.hpp        umbrella 头文件
src/                 上述声明的实现
tests/               自研极简测试框架 + 37 个用例（无外部依赖）
examples/demo.cpp    端到端演示（正确性表、紧缓冲、逐位复现、故障中止）
cmake/               find_package 包配置模板
```

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/ddp_demo
```

只构建库 / 关闭测试或示例：

```bash
cmake -S . -B build -DDDP_BUILD_TESTS=OFF -DDDP_BUILD_EXAMPLES=OFF
cmake --build build --target ddp_comm
```

## 安装与导入

```bash
cmake --install build --prefix /path/to/install
```

消费者 CMake：

```cmake
find_package(ddp_comm 1.0.0 REQUIRED)
add_executable(my_app main.cpp)
target_link_libraries(my_app PRIVATE ddp::ddp_comm)
```

```cpp
#include "ddp_comm/ddp_comm.hpp"

using namespace ddp;

int main() {
    const int ranks = 4;
    const std::size_t length = 1003;          // 不被 4 整除
    TensorSet inputs(ranks, std::vector<float>(length));
    // ... 填充每个 Rank 的张量 ...

    CollectiveOptions options;
    options.algorithm = Algorithm::Hierarchical;  // Ring / DoubleBinaryTree / Hierarchical
    options.op = ReduceOp::Avg;
    options.chunkSize = 64;
    options.ranksPerNode = 2;                    // 2 节点 x 2 Rank
    options.channel.capacityBytes = 1 << 16;     // 有界缓冲
    options.channel.halfDuplex = true;           // 半双工链路模型

    CollectiveResult result = runCollective(inputs, options);  // 多线程仿真
    if (!result.ok) { /* result.rankErrors 含每个 Rank 的错误 */ }

    // 确定性单线程后端（固定秩序推进，可死锁检测、输出轨迹）：
    options.deterministicSimulation = true;
    CollectiveResult det = runCollective(inputs, options);

    // 与全局参考归约比对：
    std::vector<float> reference = referenceAllReduce(inputs, ReduceOp::Avg);
    // tensorsNear(result.outputs[0], reference, 1e-4f)
}
```

## 直接使用调度器与可注入通道

```cpp
Partition partition = makePartition(length, ranks, chunkSize);
Schedule ring   = buildRingAllReduce(partition, ranks, ReduceOp::Sum);
Schedule dbt    = buildDoubleTreeAllReduce(partition, ranks, ReduceOp::Sum);
NodeTopology topo = NodeTopology::makeUniform(ranks, ranksPerNode);
Schedule hier   = buildHierarchicalAllReduce(partition, topo, ReduceOp::Sum);

// 确定性仿真（含精确缓冲占用、half-duplex 争用计数、事件轨迹）
DeterministicResult det = runDeterministic(ring, inputs,
                                            DeterministicConfig{/*capacity*/});

// 多线程仿真：通道是可注入的 IChannel，可用装饰器注入停滞/故障
auto channel = std::make_shared<BoundedSimChannel>(ranks, ChannelConfig{});
ThreadedRunResult threaded = runThreaded(ring, inputs, channel);
```

自定义通道只需实现 `IChannel`（`send/recv/abort/stats`），即可把同一套调度 IR
运行在真实网络、共享内存或故障注入通道上。

## 协议与确定性说明

- **Ring**：微块按 N 路余数分片归属 home；Reduce-Scatter 中每个微块沿环走
  `N-1` 跳，接收端按固定跳序把局部和折叠进累加块；AllGather 中归约完成块从最终
  属主沿同方向再转 `N-1` 跳覆盖所有 Rank。
- **Double Binary Tree**：构造两棵堆式平衡二叉树（顺序 `0..N-1` 与逆序
  `N-1..0`，根分别为 0 与 N-1），微块流按 id 前后两半分别交由两棵树执行
  up-tree 归约 + down-tree 广播；子节点按固定位置顺序合并。
- **Hierarchical**：① 各节点内固定二叉树归约到 leader；② 所有 leader 之间执行
  Ring AllReduce（微块按 leader 数均衡分配 home，复用同一调度 IR）；③ 各节点内
  二叉树广播回全部成员。跨节点传输的端点必为 leader（有测试断言）。
- AVG 的 `1/N` 缩放由调度末尾的 `Scale` 指令在每个 Rank 上以同一浮点因子执行；
  MAX/MIN 与顺序无关。
- 确定性后端按 Rank 固定顺序协作推进程序计数器，一轮无任何指令推进即判定
  `DeadlockError` 并输出各 Rank 阻塞点与边占用诊断。

## 故障语义

- `BoundedSimChannel` 的每个阻塞等待都支持 `opTimeout`（超时抛 `TimeoutError`）
  与共享 `AbortToken`；`abort(reason)` 置位并唤醒所有边的条件变量。
- 任一 Rank 工作线程抛异常后，运行器捕获 `exception_ptr`、调用 `channel->abort`，
  其余阻塞 Rank 以 `CollectiveAborted` 退出；`runThreaded` join 全部线程后返回
  每个 Rank 的错误信息，不会挂死。
- `tests/test_fault.cpp` 用 `StallChannel` 装饰器制造单 Rank 停滞触发真实超时，
  以及用传输延迟 + 看门狗 `abort` 验证外部中断的全对端干净中止（各重复 10 次稳定）。

## 验证结果（本环境）

- `cmake --build build`：库、测试、示例在 `-Werror` 下零警告。
- `ctest`：`ddp_tests` 37/37 通过（约 19 秒）。
- 压力扫描 `stress`（TMPDIR 临时程序，覆盖 1792 组配置 × 每配置多后端/紧缓冲）：
  `failures=0`；另有 10 轮紧缓冲重复多线程探针无失败。
- ThreadSanitizer 全量测试：无 data race / 死锁报告。
- 安装到前缀后，独立消费者工程经 `find_package(ddp_comm)` 与 `ddp::ddp_comm`
  以同样严格警告编译并运行正确。
