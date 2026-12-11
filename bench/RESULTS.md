# 验证与性能记录

环境：macOS arm64，Apple Clang 21.0.0，CMake Release（`-O3 -DNDEBUG`），单进程单线程基准；机器有 10 个 CPU，但本项目与基准未使用并行。

## 正确性测试

- `ctest --test-dir build-release --output-on-failure`：`core` 与 `random_oracle` 全部通过。
- `random_oracle`：40 个确定性随机多孔洞域、1000 个查询，与独立全可见性图 + Dijkstra oracle 比较；默认小规模路径由库内精确可见性图求解。
- `tests/test_core.cpp` 覆盖解析绕障长度、外边界/孔洞角点、共线连续边与中点、`10^8` 坐标跨度、单点相切孔洞、域外/孔洞内/相同点状态和批量接口。

## 目标规模压测

命令：

```bash
./build-release/gsb_bench --full
```

生成规模：204,173 条边界线段、3,000 个孔洞、50,000 个查询；`--full` 强制大规模三角网格路径并开启逐段合法性校验。

本机结果：

```text
BENCH config holes=3000 boundary_segments=204173 queries=50000
FULL build_seconds=31.352904083
     batch_seconds=1051.30873371
     total_seconds=1082.66479683
     queries_per_second=47.5597685027
     non_ok=0 status_counts=50000/0/0/0/0 verify=1
     peak_rss_mib=226.515625
```

峰值内存低于 384 MiB 约束；50,000 个结果全部为 `OK` 并通过路径校验。预处理和主要数据结构为 O(n) BVH/三角网格，未构造 O(n²) 全可见性图。

## 朴素参照对照

`gsb_bench` 内置直接扫描全部边界线段的朴素全可见性图参照。约 443 条线段的 `--quick --mesh` 运行中，朴素参照（图构建 + 100 查询）约 1.391 s，网格引擎对照段约 0.00815 s，测得约 170.7× 单轮加速；该强制网格小样本用于性能对照，其走廊长度不参与正确性判据。全局长度正确性由 `random_oracle` 的精确可见性图对拍和 `core` 解析用例保证；默认 `exact_vertex_limit=1200` 会在小规模域启用精确图。
