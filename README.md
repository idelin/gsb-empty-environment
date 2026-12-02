# ecbuild — C++17 动态依赖图与 Early Cutoff 调度库

`ecbuild` 是一个可嵌入、header-only、零外部依赖的增量构建调度库。它使用
内容摘要而不是时间戳判断增量性，支持动作运行期间/运行之后登记的动态
头文件依赖，并在上游产物哈希未变化时跳过下游动作。

## 特性

- 文件节点 / 动作节点的有向二部图，以及派生的动作级依赖图。
- SHA-256 内容摘要；缺失文件不会被误判为空文件。
- 每个动作保存上一次成功执行的输入、输出摘要快照。
- 从源文件变化和缺失/被篡改产物出发，计算脏动作闭包。
- 按拓扑依赖并发派发就绪动作，线程数可配置。
- 动作完成后重新哈希输出；输出摘要完全一致时，下游候选动作按输入摘要
  快照直接跳过（Early Cutoff）。
- `ActionContext::addDependency()` 支持动作执行期间即时登记动态依赖；
  新边提交前做完整环检测，成环立即抛出 `DependencyCycleError` 并中止构建。
- GNU make 风格 depfile 解析；成功后用本次依赖集合整体替换旧动态依赖集合。
- 若动作动态发现了之前未等待的生成文件，调度器会等待生产者并自动重跑，
  避免使用未完成的生成头文件。
- 动作失败只影响本次构建，拒绝的动态边不会污染图；修复后可继续增量构建。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

也可以直接把 `include/` 加入工程，并链接系统线程库。

## 最小示例

```cpp
#include "ecbuild/ecbuild.hpp"

#include <cstdlib>
#include <stdexcept>

ecbuild::BuildEngine engine(4);  // 最多 4 个动作并行

ecbuild::ActionSpec compile;
compile.name = "compile";
compile.inputs = {"src/main.c"};
compile.outputs = {"build/main.o"};
compile.depfiles = {"build/main.d"};  // 可由编译器 -MF 生成
compile.run = [](ecbuild::ActionContext& context) {
  // 这里可启动编译器，也可执行进程内动作。
  // 动态发现也可直接登记，立即进行成环检查：
  // context.addDependency("include/config.h");
  std::system("cc -MMD -MF build/main.d -c src/main.c -o build/main.o");
};

ecbuild::ActionSpec link;
link.name = "link";
link.inputs = {"build/main.o"};
link.outputs = {"build/app"};
link.run = [](ecbuild::ActionContext&) {
  std::system("cc build/main.o -o build/app");
};

engine.addAction(std::move(compile));
engine.addAction(std::move(link));

auto result = engine.build();
if (!result.success) {
  // result.cycleDetected 表示动态依赖成环。
  throw std::runtime_error(result.error);
}
```

动作回调在工作线程执行。回调抛出的 `std::exception` 会使本次构建失败；
成功返回后，库会读取 `depfiles`、替换动态依赖、重新哈希所有输出。

## 调度语义

1. 构建开始时刷新所有文件节点的当前摘要。
2. 未执行过、输出缺失/被改动、任一已知输入（含旧动态依赖）摘要变化或
   依赖集合变化的动作进入脏集合；脏集合沿输出消费者闭包向下传播。
3. 仅当所有候选生产者已完成时，消费者才进入就绪队列；无依赖候选动作
   可并发执行。
4. 执行前再次比较动作的输入/输出摘要快照。若全部一致，则直接标记
   skipped，不调用回调。
5. 动作成功后记录新输入/输出摘要，并完成动态依赖集合的原子替换。
6. 若输出摘要与上次记录完全一致，则下游消费者在就绪时会命中第 4 步并
   被跳过；若输出有变化，消费者会因输入摘要变化而正常执行。

因此“最小执行集”由内容摘要决定，与文件 mtime、构建并发度及完成顺序无关。
在动作确定性且成功写完全部声明输出这一前提下，任意轮增量构建的最终文件
内容与全量干净构建一致。

## 动态依赖与 depfile

两种方式等价，且分别覆盖“动作执行期间发现”和“动作结束读取 depfile”：

```cpp
compile.run = [](ecbuild::ActionContext& context) {
  context.addDependency("generated/schema.h"); // 立刻做环检测
  context.addDepfile("build/module.d");         // 结束时解析
};
```

depfile 解析结果中的目标会被忽略，全部 prerequisites 成为动态依赖。当前
动态集合在每次成功执行后整体替换，所以从 `a.h` 切换到 `b.h` 后，后续只
修改 `a.h` 不再触发该动作。

动态依赖若指向另一个动作的产物：

- 生产者早于本动作执行完成：建立正常拓扑边。
- 生产者在本动作之后才完成：本动作输出可能读到旧产物，调度器会等待生产者
  并自动重跑本动作。
- 新边使任何动作沿依赖方向回到自身：立即抛出 `DependencyCycleError`，
  构建停止且不提交该边。

## API 结果字段

- `actionsExecuted`：实际调用回调的次数；生成头文件延迟依赖可能导致同一
  动作重跑，因此按“次数”计数。
- `executedActions`：每次实际执行的动作名。
- `actionsSkipped`：进入候选集、但在执行前被摘要快照判定为无需执行的动作。
- `earlyCutoffs`：等于 `actionsSkipped`，即被 Early Cutoff 免掉的动作数。
- `unchangedOutputActions`：实际执行了、但输出摘要与上次完全一致的动作。
- `cycleDetected` / `error`：本次构建是否因动态环路失败及错误文本。

## 线程与嵌入边界

- `BuildEngine::build()` 内部串行化；图构造和 `graph()` 检查不要与构建并发。
- `ActionContext` 属于单个动作回调；回调派生的其他线程不应并发使用同一个
  context。
- 回调及其文件副作用由调用方负责；库负责依赖顺序、摘要判定和早截止。
- 当前实现的摘要历史保存在 `BuildEngine` 生命周期内。若需要跨进程缓存，
  应在应用层持久化摘要快照和动态依赖集合，再在启动时恢复。

## 目录

- `include/ecbuild/digest.hpp`：SHA-256 与文件摘要。
- `include/ecbuild/depfile.hpp`：make depfile 解析。
- `include/ecbuild/graph.hpp`：文件/动作图、动态边、环检测、摘要历史。
- `include/ecbuild/engine.hpp`：增量候选计算、并发拓扑调度、Early Cutoff。
- `tests/ecbuild_tests.cpp`：注释修改早截止、depfile、头文件切换、成环注入、
  并发拓扑与干净构建一致性测试。
