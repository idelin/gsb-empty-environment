# Tensor Memory Planner

一个零外部依赖、可导入的 C++17 静态张量内存规划库。它面向拓扑有序的神经网络推理计算图，完成精确生命周期推导、多级 View/Slice 别名合并、安全原地复用、确定性二维区间装箱，并输出可独立复验的形式化证书。

## 能力

- 精确计算每个张量的闭生命周期区间 `[first_op, last_op]`，覆盖多消费者、跨分支跳跃和末端边界。
- 通过显式 `AliasRelation`、`TensorSpec::alias_group` 或 `View/Slice` 操作合并 View/Slice 共享底层缓冲，并保留 root-relative 字节偏移。
- 校验并执行安全 in-place 复用：输入无更晚消费者、别名组无存活冲突、输出尺寸不大于输入；对齐约束由同址放置方程统一求解。
- 将别名组与认证通过的 in-place 边组织为物理共享类，按最大张量尺寸/跨度降序进行确定性 Best-Fit 风格偏移搜索和空洞重用。
- 输出 `CertificateReport`：逐对检查生命周期相交且非同一物理共享类的张量字节区间严格不相交，并检查所有偏移对齐、Arena 边界、生命周期元数据和复用同址条件。
- 自带无框架 CTest 测试、随机复杂 DAG 性质测试、多级别名/原地冲突用例、证书篡改检测、示例和 CMake 包导出。

## 目录

- `include/tensor_memory_planner.hpp`：公共 C++17 API。
- `src/tensor_memory_planner.cpp`：生命周期分析、共享约束、装箱和证书实现。
- `tests/test_planner.cpp`：单元测试与随机 DAG 性质测试。
- `examples/basic_plan.cpp`：分支、View、in-place 和证书打印示例。
- `cmake/tensor_memory_plannerConfig.cmake.in`：`find_package` 包配置模板。

## 构建与测试

要求 CMake >= 3.16 和支持 C++17 的编译器。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
cd build
ctest --output-on-failure
```

库目标本身使用题目要求的严格选项：

```bash
g++ -std=c++17 -Wall -Wextra -Wconversion -Werror \
    -Iinclude -c src/tensor_memory_planner.cpp -o tensor_memory_planner.o
```

安装并在其他 CMake 工程中导入：

```bash
cmake --install build --prefix /path/to/tmpm-install
```

消费者 `CMakeLists.txt`：

```cmake
find_package(tensor_memory_planner 1.0 REQUIRED)
target_link_libraries(my_app PRIVATE tmpm::tensor_memory_planner)
```

也可以直接包含 `include/tensor_memory_planner.hpp`，并链接 `libtensor_memory_planner.a`。

## 快速使用

```cpp
#include "tensor_memory_planner.hpp"

int main() {
    tmpm::GraphSpec graph;

    graph.tensors.push_back(
        tmpm::makeTensor("activation", 1024, 256));
    graph.tensors.push_back(
        tmpm::makeTensor("output", 1024, 256));

    graph.ops.push_back({"produce", {}, {0}});
    graph.ops.push_back(
        {"inplace-relu", {0}, {1},
         tmpm::OpKind::Generic, true, {}});

    tmpm::PlanResult plan = tmpm::planGraph(graph);
    if (!plan.ok || !plan.certificate.valid) {
        return 1;
    }

    // plan.allocations[1].offset == plan.allocations[0].offset
    tmpm::CertificateReport certificate =
        tmpm::verifyCertificate(graph, plan);
    return certificate.valid ? 0 : 1;
}
```

运行完整示例：

```bash
./build/tmpm_basic_plan
```

## 图模型

- `TensorId` 是 `GraphSpec::tensors` 的下标，`OpId` 是 `GraphSpec::ops` 的下标。
- `TensorSpec::size_bytes` 为张量字节数，`alignment` 为正整数对齐要求；库使用增量广义 CRT 求解任意正对齐组合，常规 16/32/64/128/256B 幂对齐自然支持。
- `TensorStorage::Arena` 张量由规划器分配；`TensorStorage::External` 表示持久常量、外部图输入或调用方已有边界存储，不占用 Arena 偏移。
- `TensorRole::GraphOutput` 或 `keep_until_graph_end=true` 会把生命周期末端扩展到最后一个操作。
- `OpSpec::in_place=true` 且未提供显式 `in_place_pairs` 时，默认考虑 `inputs[0] -> outputs[0]`。也可以显式声明多个 `InPlacePair`。
- View/Slice 可通过三种等价方式表达别名：
  1. 在 `TensorSpec::alias_group` 中使用相同非负组号；
  2. 在 `GraphSpec::aliases` 中添加 `AliasRelation`；
  3. 使用 `OpKind::View` 或 `OpKind::Slice` 且恰好一个输入、一个输出。
- `TensorSpec::alias_offset` 或 `AliasRelation::byte_offset` 表示该视图相对共享缓冲原点的累计字节偏移；多级 View/Slice 通过并查集形成同一别名组。

## 生命周期与共享分析

对每个张量：

1. 有生产者时，`first_op` 初始化为生产者操作下标；无生产者但有消费者时，取最早消费者；图输入可从操作 0 开始。
2. `last_op` 取生产者和所有消费者操作下标的最大值，因此多消费者和跨分支跳跃会被精确包含。
3. 图输出或显式边界张量可延长到最后一个操作。
4. 同一 View/Slice 别名组合并为一个物理布局类，其时间范围取所有成员区间的并集，字节坐标保留各自 root-relative offset。
5. 每个 in-place 候选依次检查 Arena 存储、输出尺寸、当前操作之后是否还有消费者、源别名组成员是否仍存活、重复绑定以及偏移约束一致性。只有通过全部条件的边才进入共享类。

别名偏移与 in-place 同址约束通过带权并查集/加权连通分量求解：复用边要求两个端点的最终绝对地址相同，别名坐标差被转换为共享类原点偏移。随后对每个共享类求解：

```text
class_base + relative_offset_i ≡ 0 (mod alignment_i)
```

## 确定性装箱

每个物理共享类是一个不可拆分的二维矩形集合：时间维使用合并闭区间，内存维使用一组带对齐约束的字节区间。

- 排序键为 `max_member_size` 降序、`span_bytes` 降序、最小张量 ID 升序。
- 候选基址来自 `0`、当前 Arena 高水位以及所有已放置类的基址/末端边界；每个锚点通过 CRT 转换为满足全部对齐约束的最小候选。
- 候选必须通过闭时间相交和半开字节区间碰撞检查；相邻区间 `[a,a+s)` 与 `[b,b+size)` 在 `a+s == b` 时视为不相交。
- 合法候选按 `(new_arena_end, growth, fit_slack, base)` 字典序选择，实现确定性的紧凑偏移与碎片空洞重用。
- 若所有边界候选都碰撞，`arena_size` 锚点的对齐追加候选保证总可放置；整数溢出或不可满足的对齐同余会返回明确错误。

## 形式化证书

`planGraph` 成功前会调用独立的 `verifyCertificate`。证书重新构建生命周期和共享关系，并验证：

- 每个 Arena 张量都有合法偏移，且 `offset % alignment == 0`。
- `[offset, offset + size_bytes)` 不越过声明的 Arena。
- 结果中的生命周期、尺寸、对齐和复用决策与图分析一致。
- 对每一对生命周期相交的 Arena 张量：
  - 若属于同一别名组或认证通过的 in-place 共享类，计入有意共享豁免；
  - 否则必须满足 `first.end <= second.offset` 或 `second.end <= first.offset`。
- 每条非纯别名的 accepted in-place 边，其输入和输出必须获得相同偏移。
- 篡改任何偏移都会使 `CertificateReport::valid` 变为 `false` 并给出错误明细；`examples/basic_plan.cpp` 会打印证书摘要。

## 随机验证

`tests/test_planner.cpp` 包含：

- 多消费者分支和跨分支生命周期断言。
- 安全链状 in-place、其他消费者冲突、别名存活冲突、尺寸超限冲突。
- 四级以下多 View/Slice 链的 root-relative 偏移和对齐断言。
- 非幂对齐移位 View 的增量 CRT 对齐求解回归（`64B` 根与偏移 `64B` 的 `256B` 视图得到 `192/256` 偏移）。
- 无效 ID、重复生产者、逆拓扑序、零尺寸等错误图。
- 证书篡改检测和确定性重复规划。
- 24 个 1024B/256B 对齐张量的长链压缩用例。
- 120 个固定种子、每图最多 36 个操作的随机复杂分支 DAG，覆盖随机多输入、多输出、View/Slice、图输出边界和 in-place 提示。
- 一个 140 操作的大型随机 DAG 冒烟测试。

当前本地严格构建下，测试可执行文件报告 `checks=13936 failures=0`。另有 10,000 个额外模糊种子（操作数 1–110）全部通过证书校验；该批统计的规划 Arena 总量为 `238,812,448B`，原始 Arena 张量字节总量为 `396,667,696B`。测试还在 AddressSanitizer + UndefinedBehaviorSanitizer 下通过。

## 设计边界

- 输入图必须按拓扑序给出；规划器会校验生产者操作早于消费者操作，但不会替代编译器进行拓扑排序。
- 库只做静态偏移规划和证书校验，不分配设备内存、不执行算子、不依赖网络或第三方库。
- 规划结果是确定性的；相同 `GraphSpec` 重复调用得到相同偏移、Arena 大小和复用决策。
