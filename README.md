# memplan — 静态计算图显存工作区规划库

零外部依赖的 C++17 静态显存（workspace）规划与冲突核验库，面向 TensorRT / XLA / TVM
风格推理编译器后端。将生命周期各异的中间激活、视图（View/Slice）、就地（in-place）
别名张量与 `pinned` 权重映射到单一连续字节工作区。

## 特性

- 完整输入规范：`id`、`size_bytes`、`alignment`（2 的幂）、闭区间生命周期
  `[birth_op, death_op]`、可选 `in_place_of` 与 `view_of(parent_id, rel_offset)`、
  `pinned` 标记。
- View 链生命周期延长：父张量的有效 `death_op` 自动延长到全部派生 View 的最大
  `death_op`，防止其存储被提前复用；视图偏移为相对偏移的链式求和，并校验不越界。
- 安全 in-place 合并：仅当源张量在改写算子时刻仍存活、无其他活跃非别名消费者、
  无更长寿命的派生 View、且未被其他 in-place 占用时才共享同一偏移；否则自动拒绝
  并在 `PlanResult::in_place_rejections` 给出原因，张量退化为独立分配。
- `pinned` 张量占用保留区，任何中间激活（含其他 pinned 组）都不可复用其字节区间。
- 两种确定性策略并自动择优（峰值相同优先 size 策略）：
  - `size_best_fit`：按尺寸降序，在满足全部对齐相位约束的空洞中选最小可容纳空洞
    （Best-Fit-Gap），无合适空洞时在工作区尾部扩展。
  - `greedy_breadth`：按张量所处生命周期窗口的拥挤度（与之同时存活的总字节数）
    降序，再以 Best-Fit-Gap 落位。
- 独立 O(N²) 核验器 `verify_plan`：不依赖规划器内部状态，重新推导视图森林、
  DSU 别名关系与 in-place 合法性，逐张量校验对齐/越界/视图相对偏移，逐对校验
  同时存活且非合法别名张量的字节区间 `[offset, offset+size)` 零交集。
- 输出理论下界 `peak_live_lower_bound`（别名合并后同时存活组的最大总字节）、
  朴素无复用峰值 `naive_no_reuse_peak` 与碎片率
  `fragmentation_ratio_x1e4 = workspace / lower_bound`（×1e4 定点数）。

## 目录结构

```
include/memplan/memory_planner.h   公共 API（零依赖，仅标准库）
src/memory_planner.cpp             校验、视图森林、DSU 别名、两种策略、核验器
tests/test_memory_planner.cpp      10 组验收测试（含对抗性篡改核验）
demo/demo.cpp                      残差分支图规划示例与指标打印
CMakeLists.txt                     -Wall -Wextra -Wconversion -Wpedantic -Werror
```

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/memplan_demo
```

也可不使用 CMake 直接嵌入编译：

```bash
g++ -std=c++17 -Wall -Wextra -Wconversion -Wpedantic -Werror \
    -Iinclude src/memory_planner.cpp your_app.cpp
```

## 最小用法

```cpp
#include "memplan/memory_planner.h"

memplan::TensorSpec a;
a.id = "a"; a.size_bytes = 4096; a.alignment = 256;
a.birth_op = 0; a.death_op = 1;

memplan::TensorSpec b = a;
b.id = "b"; b.birth_op = 1; b.death_op = 2;
b.in_place_of = "a";  // 请求就地复用，规划器会验证安全性

memplan::PlanResult plan = memplan::plan({a, b});
if (!plan.ok) { /* plan.error 为结构性错误 */ }

memplan::VerifyReport report =
    memplan::verify_plan({a, b}, plan.assignments, plan.workspace_size);
// report.ok == true 表示全对零冲突且对齐全部满足
```

## 关键语义说明

- 生命周期为闭区间，`death_a >= birth_b && death_b >= birth_a` 判定同时存活。
- 视图不拥有分配：其绝对偏移等于具体根张量偏移加链上全部 `rel_offset`；同属一个
  视图森林的张量天然允许字节区间相交。
- 接受的 in-place 对通过并查集与源张量合并为同一所有权组，共享偏移、合并生命周期
  与对齐相位约束；约束相位冲突或视图越界属于结构性错误并直接返回 `ok=false`。
- 规划结束后内部自动调用一次 `verify_plan`，任何自相矛盾都会使 `PlanResult.ok`
  为假，避免下游拿到未经验证的布局。
