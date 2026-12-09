# SpatialIndex

零第三方依赖的 C++17 精确空间检索库，面向激光雷达点云与多模态特征的高维浮点特征（8–20 维）。

## 能力

- 索引构建：自适应多扇出 k-means 聚类树、AABB 保守下界、连续坐标布局与原始点编号映射。
- 批量前 K 近邻：`batchKnn`，支持调用方预分配输出和每工作线程复用 `QueryWorkspace`；查询热路径不做堆分配。
- 批量定半径查询：`batchRadiusCounts` + `batchRadiusFill` 零分配两阶段接口，以及返回扁平化结果的 `batchRadius` 便利接口。
- 增量更新：`insertPoints` 追加少量新点并维护 delta 索引；`softDelete` 使用位图软删除；`compact` 合并 delta 并重建主树。
- 精确性：所有剪枝均基于保守 AABB 下界和浮点余量；KNN 按 `(距离平方, 点编号)` 升序稳定输出。测试与全量欧氏暴力逐项比对。
- 输入安全：拒绝维度超出 8–20、空数据/空指针、非有限坐标、负半径/NaN 半径、`K<=0` 或 `K>活跃点数`、workspace 容量不足等。
- ARM64 热路径使用 NEON；其他平台使用带多个累加器的可移植标量内核。

## 目录

- `include/spatial_index/spatial_index.hpp`：公共 API。
- `src/spatial_index.cpp`：索引、遍历、距离内核、增量与半径实现。
- `tests/test_spatial_index.cpp`：无外部测试框架的自动化测试，共 1986 项检查，包含查询热路径 `operator new` 计数探针。
- `bench/bench_spatial_index.cpp`：150 万点、16 维、10 万查询基准和朴素线性扫描对照。
- `CMakeLists.txt`：库、测试、基准与 sanitizer 构建。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

当前 macOS 镜像中的 `/usr/bin/ar`、`/usr/bin/ranlib` 可能是触发 `xcode-select` 的选择器占位程序；`CMakeLists.txt` 会在 Apple 平台自动优先使用
`/Library/Developer/CommandLineTools/usr/bin/ar` 与 `ranlib`。

内存安全与未定义行为检测：

```bash
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug -DSPATIAL_INDEX_SANITIZE=ON
cmake --build build-asan -j
ASAN_OPTIONS=detect_leaks=0:abort_on_error=1 \
UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
ctest --test-dir build-asan --output-on-failure
```

在本机 Apple Silicon 上，上述普通 CTest 与 ASan+UBSan CTest 均通过；测试覆盖共点重合、等距编号并列、退化低维超平面、`1e-30/1e30` 与 `FLT_MAX` 尺度、非法输入、半径边界、增删改/压缩，以及 KNN/半径查询期间零 C++ 堆分配。

## API 示例

```cpp
#include "spatial_index/spatial_index.hpp"

using namespace spatial_index;

SpatialIndex index;
BuildOptions options;
options.leaf_capacity = 32;
options.fanout = 4;

PointCloudView cloud{/*dimension=*/16, /*count=*/n, points.data()};
if (index.build(cloud, options) != Status::Ok) { /* handle */ }

QueryWorkspace workspace = index.createWorkspace();  // 每工作线程一个
std::vector<KnnResult> results(static_cast<std::size_t>(query_count) * k);

Status status = index.batchKnn(
    queries.data(), query_count, k, results.data(), workspace);

// results[q*k + j] 已按欧氏距离升序、同距按 id 升序排列。
```

半径查询的零分配两阶段用法：

```cpp
std::vector<std::uint32_t> counts(query_count);
index.batchRadiusCounts(queries.data(), query_count, radii.data(),
                        counts.data(), workspace);

std::vector<std::uint32_t> offsets(query_count + 1);
for (std::size_t q = 0; q < query_count; ++q)
  offsets[q + 1] = offsets[q] + counts[q];

std::vector<RadiusResult> hits(offsets.back());
RadiusBuffer buffer{offsets.data(), hits.data(), hits.size()};
index.batchRadiusFill(queries.data(), query_count, radii.data(),
                      buffer, workspace);
```

增量更新：

```cpp
std::uint32_t first_new_id = 0;
index.insertPoints(new_cloud, &first_new_id);
index.softDelete(deleted_ids.data(), deleted_ids.size());
index.compact();  // 可选：把 delta 合并回主树
```

## 基准

```bash
./build/spatial_index_bench --leaf 32 --fanout 4 \
    --verify 64 --brute-q 128 --radius-q 10000
```

基准默认生成确定性的 150 万点、16 维非均匀条带聚集数据和 10 万条同分布查询；输出包括构建时间、索引内存/原始裸数据比例、BatchKNN 墙钟与线程 CPU 时间、正确性抽检、朴素线性扫描外推加速比和半径查询统计。`--check-target` 会在 KNN 超过 180 ms、内存比超过 1.9 或校验失败时返回非零。

在当前共享负载较高的开发容器中，`--leaf 32 --fanout 4` 的 10 万查询线程 CPU 约 0.40–0.47 s；`--leaf 48 --fanout 4` 的一次复测约 0.37 s CPU、内存比约 1.30。同期朴素线性扫描按 16–32 条查询实测外推，相对索引的加速比约 1100–1500×；32–64 条查询的 ID 与距离抽检全部通过。宿主机 load average 常在 50–230，墙钟时间会因跨容器抢占明显波动，因此绝对 180 ms 阈值应在低负载或指定单核参考环境中用同一命令复测。库的单线程查询路径只使用调用方预分配的输出和 `QueryWorkspace`，不发生动态堆分配。

## 设计说明

- 树节点保存轴对齐包围盒；最佳优先遍历按保守下界排序，只有当下界严格大于当前第 K 个键时才停止/剪枝，等距候选始终保留并由堆按 `(score,id)` 处理。
- 坐标在构建后按叶块重排为连续行布局，叶扫描顺序对 NEON 友好；D=16 使用专门的 4×float NEON 距离内核。
- `QueryWorkspace` 的遍历堆容量在查询前分配；K≤64 且坐标尺度安全时使用栈上紧凑 float K 堆，大 K 或极端尺度使用通用 double 结果堆。
- 软删除位图和 delta 树保证少量新增/删除不需要全量重建；`compact()` 提供周期性合并。
