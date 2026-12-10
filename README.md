# Tail Risk Sketch

纯 C++17 标准库、header-only 的流式加权尾部风险统计模块，位于
[`include/tail_risk/tail_risk.hpp`](include/tail_risk/tail_risk.hpp)，命名空间
`tail_risk`。支持增量/批量更新、任意层级状态合并、二进制序列化、结构化错误、
固定内存和极端权重尺度。

## 快速使用

```cpp
#include "tail_risk/tail_risk.hpp"

using namespace tail_risk;

TailRiskSketch sketch;
sketch.update(value, weight);
sketch.update_batch(values.data(), weights.data(), values.size());
sketch.flush();

auto result = sketch.tail_risk(0.9999);
if (result.ok()) {
    double q = result.value().quantile;
    double cte = result.value().conditional_tail_expectation;
}

TailRiskSketch shard;
sketch.merge(shard);

auto bytes = sketch.serialize();
auto restored = TailRiskSketch::deserialize(bytes);
```

完整 API、错误码、数值设计和验证说明见
[`docs/USAGE.md`](docs/USAGE.md)。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure

./build/tail_risk_bench --n=10000000 --cap=65536
./build/tail_risk_bench --n=10000000 --cap=65536 --shards=8
```

当前交付包含：

- `include/tail_risk/tail_risk.hpp`：核心模块。
- `tests/tail_risk_test.cpp`：错误契约、仿射不变量、序列化、分片拓扑、极端权重和内存边界测试。
- `bench/bench_tail_risk.cpp`：千万级样本和分片合并基准。
- `CMakeLists.txt`：`tail_risk` INTERFACE 库、`tail_risk_test`、`tail_risk_bench` 和 CTest。

本机 Apple Clang 21 / arm64 Release 验证中，CTest 全部通过；千万级带权样本
（含最终 flush）更新约 `0.69–0.76s`，默认状态常驻约 `15.6 MB`（约 `14.9 MiB`）。
