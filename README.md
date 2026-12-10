# mt-topology — 千万面片三角形网格拓扑构建与校验组件（C++20）

面向工业有限元前处理的**单核、纯标准库、可静态链接**网格拓扑引擎。对
1000 万三角形面片的非结构化三维网格，一次性产出：

- 全量**边–面拓扑邻接表**（规范无向边键 + CSR 紧凑邻接，含面号、局部边号、绕向）；
- **非流形边**（入射面数 ≥ 3）与**边界边**（入射面数 = 1）的有序集合；
- 确定性的**边界环 / 边界链**提取与规范化表示；
- **孤立悬空顶点**（声明顶点中未被任何有效面引用者）；
- 基于共边连通的**连通壳体划分**（规范编号、升序面表、闭合/非流形标记）；
- 严格的输入校验：**越界顶点索引**、**重复顶点退化面**、可选坐标下的**零面积共线面**，
  支持“整单拒绝”或“跳过坏面构建有效子集”两种策略。

所有结果与独立的 `std::map` / `std::unordered_map` 参考实现逐字段一致；
千万级压测的规范转储（非流形边、边界环、逐面壳体归属、壳体 CSR、悬空顶点）
与标准关联容器基线 **100% 匹配**。

## 实测性能（Apple Silicon，单线程，Release `-O3 -std=c++20`）

压测网格由 `mt-bench gen` 确定性生成（种子 `20261211`）：
2400 个四级细分闭合四面体壳（9,830,400 面）+ 100 个 26×26 开放网格
（135,200 面）+ 2000 个重复面 + 324 个非流形边扇（32,400 面）+ 5000 悬空顶点，
合计 **10,000,000 面 / 5,030,300 顶点 / 15,018,400 唯一边**；
含 6,324 条非流形边、75,200 条边界边、16,300 个环/链、2,500 个壳体（2,097 闭合）。

| 实现 | 构建耗时 | 峰值 RSS |
| --- | --- | --- |
| 本组件（混合计数分组 + CSR + DSU） | **安静窗口 0.52–0.59 s**；共享宿主高负载下 0.60–0.67 s | **约 631 MB / 602 MiB**（稳定） |
| 标准 `std::unordered_map<uint64_t, vector<uint32_t>>` 基线 | 约 12.4–17.0 s（同机多次中位 ~13.4 s） | 约 2.0 GB（1940 MiB） |

配对测量的加速比约 **24–29×**（最佳一次：fast 0.521 s vs 基线 12.55–17.0 s）；
任务书给出的既有方案为 14 s / 5 GB（比本仓库内置基线更重：逐边堆向量、约 5 GB
驻留），以 14 s 为分母、fast 最佳 0.52 s 计约 **27×**。在共享宿主
`loadavg > 100` 的极端争用窗口，`scripts/run_stress.sh` 的多次中位对比会降到
约 21–24×（计时被调度/带宽争用放大；内存与一致性结论不受影响）。内存稳定低于
**640 MB** 目标。完整可复现实验与数值见 `STRESS_REPORT.txt`
（由 `scripts/run_stress.sh` 生成，脚本对 fast 5 次 / base 3 次取统计）。

> 说明：macOS 的 libmalloc 对超大 `new[]` 块在释放后仍保留进程驻留，
> `ru_maxrss` 为分配高水位；上表峰值即 `getrusage(RUSAGE_SELF).ru_maxrss`。
> 引擎活跃工作集（不含分配器缓存）约 530 MiB，主要为输入三角索引 114 MiB
> 与边表 CSR（键 115 + 偏移 57 + 邻接 114 + 分类 14 MiB）及壳体数组。

## 目录结构

```
include/mesh_topology/mesh_topology.hpp         # 公共 C++20 API（Topology/Options/…）
include/mesh_topology/mesh_topology_report.hpp  # 规范报告、二进制转储、JSON、比对
include/mesh_topology/mesh_mesh_io.hpp          # MTM/OBJ/MTXT 网格读写
include/mesh_topology/mesh_topology_c.h        # 稳定 C ABI（可被 Python/Go 等 ctypes/cgo 驱动）
src/mesh_topology.cpp                          # 校验 + 混合分组 + 环追踪 + DSU 壳体
src/mesh_topology_report.cpp                   # CanonicalReport / MTTOPO1 转储 / JSON / 比对
src/mesh_mesh_io.cpp                           # 三种网格格式
src/mesh_topology_c.cpp                        # C ABI 实现
apps/mt_cli.cpp                               # mt-topology 命令行
apps/mt_bench.cpp                              # gen / fast / base / compare 压测与差分
tests/test_mesh_topology.cpp                   # 手写用例 + 数千组随机/结构化差分 + C ABI
tests/data/                                    # OBJ/MTXT 夹具
scripts/run_stress.sh                          # 一键千万级压测 + 一致性 + 加速比/内存报告
CMakeLists.txt                                 # 静态库 + CLI + bench + CTest
```

## 构建

要求 CMake ≥ 3.16 与支持 C++20 的编译器（实测 Apple Clang 21 / clang 18 / GCC 13）。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

产物：

- `build/libmesh_topology.a`：纯标准库静态库（无第三方依赖；Linux 下可直接
  `-static` 链接，macOS 使用系统 libc++ 运行时）；
- `build/mt_topology_cli`：命令行工具；
- `build/mt_topology_bench`：压测/基线/比对工具；
- `build/mesh_topology_tests`：差分测试（CTest 注册 4 个测试）。

CMake 选项：`MT_BUILD_APPS=ON`（默认）、`MT_BUILD_TESTS=ON`（默认）。

直接用编译器集成（不经过 CMake）：

```bash
clang++ -std=c++20 -O3 -Iinclude your_app.cpp \
    src/mesh_topology.cpp src/mesh_topology_report.cpp \
    src/mesh_mesh_io.cpp src/mesh_topology_c.cpp -o your_app
```

## 命令行用法

```bash
# 构建拓扑并输出 JSON 报告到 stdout（严格模式：发现坏面退出码 3）
./build/mt_topology_cli build mesh.obj

# 跳过坏面，构建有效子集；同时写 JSON 与二进制规范转储
./build/mt_topology_cli build mesh.mtm --allow-invalid \
    --json report.json --dump report.dump

# 仅做校验/分析开关
./build/mt_topology_cli build mesh.mtxt --no-loops --no-shells
```

退出码：`0` 成功；`2` 用法/IO/解析错误；`3` 严格校验拒绝（JSON 中含 `issues`）。

## 网格格式

- **`.mtm`（推荐，压测格式，小端二进制）**：魔数 `MTM1`，u32 版本=1、
  u32 flags（bit0=含 float64 坐标）、u32 `vertexCount`、u32 `faceCount`，
  随后 `3*faceCount` 个 u32 索引；flags 置位时再跟 `3*vertexCount` 个 float64 坐标。
- **`.obj`**：解析 `v x y z` 与 `f`（支持 `v/vt/vn`、负索引；多边形扇化为三角形）。
- **`.mtxt`**：首行 `V F`，随后 V 行 `x y z`，再 F 行 `a b c`（0 基索引）。

## C++ API 速览

```cpp
#include "mesh_topology/mesh_topology.hpp"
using namespace mt;

std::vector<uint32_t> triangles = /* 3*F，行优先 [f*3+slot] */;
Options opt;
opt.vertexCount = /* 声明顶点数 V；0 表示按最大索引推断 */;
opt.positions = {coords.data(), coords.size()}; // 可选，3*V 个 double
opt.areaEpsilon = 0.0;                          // 面积 <= eps 判零面积（0=精确为零）
opt.allowInvalidFaces = false;                   // true=跳过坏面继续构建

Topology topo = buildTopology(std::span<const Index>(triangles), opt);
if (!topo.buildCompleted) {
    for (const FaceIssue& issue : topo.issues) { /* face/code/slot/index/area */ }
    return; // 严格拒绝
}

for (uint32_t e = 0; e < topo.edgeCount(); ++e) {
    uint64_t key = topo.edgeKey(e);              // (min<<32)|max
    EdgeClass cls = topo.edgeClass(e);           // Boundary/Manifold/NonManifold
    for (uint32_t j = 0; j < topo.edgeRefCount(e); ++j) {
        EdgeRef ref = topo.edgeRef(e, j);        // face / localEdge / direction
    }
}
for (uint32_t id : topo.closedLoopIds) {
    LoopView loop = topo.loop(id);               // 规范化顶点环 + 边走边
}
for (uint32_t id : topo.closedShellIds) {
    ShellView shell = topo.shell(id);            // 升序面表、闭合/非流形标记
}
for (Index v : topo.danglingVertices) { /* ... */ }
```

完整字段见 `include/mesh_topology/mesh_topology.hpp`。规范报告与跨实现比对：

```cpp
CanonicalReport report = makeCanonicalReport(topo);
std::ofstream out("report.dump", std::ios::binary);
writeCanonicalDump(report, out);                 // 或 writeTopologyCanonicalDump(topo, out)
CanonicalReport ref; std::ifstream in("ref.dump", std::ios::binary);
readCanonicalDump(in, ref);
std::string diff;
bool same = reportsEqual(ref, report, &diff);    // 逐字段语义比对
```

C ABI（`mesh_topology_c.h`）：`mt_build_canonical_dump()` 直接产出同一
`MTTOPO1` 二进制转储，`mt_free()` 释放；严格校验失败返回
`MT_VALIDATION_REJECTED` 并给出错误串。

## 输出语义（与参考实现对齐的约定）

- **边身份**：无向规范键 `(min(a,b) << 32) | max(a,b)`，与绕向/输入顺序无关；
  边 ID 按规范键升序分配。
- **边分类**按入射面数：`1=Boundary`、`2=Manifold`、`>=3=NonManifold`。
  每个三角形的三条局部边槽位固定为 `0=(v0,v1)`、`1=(v1,v2)`、`2=(v2,v0)`，
  邻接字打包为 `(face<<3)|(localEdge<<1)|directionBit`。
- **边界环**：在边界边图上以“最小另一端顶点”为确定性 Tie-break 追踪；
  闭合环规范化为“最小顶点起始 + 字典序较小方向”，输出规范顶点序列与排序后的边键集合；
  分支边界图产生的开链单独标记 `closed=false`（压测中的非流形扇即产生确定性的
  四顶点环/链分解）。
- **壳体划分**：对共享任意规范边的面做并查集连通；组件 ID 按各组件最小面号
  升序分配，`shellFaces` 每壳升序；无边界边的组件记为闭合壳
  （含非流形边但无边界的重复面/共边壳体仍计入闭合，并置 `hasNonManifoldEdge`）。
- **悬空顶点**：有效面边端点集合之外的声明顶点，升序输出。
- **拒绝规则**：`OutOfRange`（索引 ≥ `vertexCount`，逐槽位报告）、
  `DuplicateVertex`（面内任意两索引相等，必为零面积）、`ZeroArea`
  （提供坐标且叉积面积 ≤ `areaEpsilon`）。严格模式返回 `buildCompleted=false`
  且不产出拓扑表；`--allow-invalid`/`allowInvalidFaces=true` 时跳过坏面，
  `componentOfFace` 中坏面位置为 `UINT32_MAX`。

## 算法与复杂度

1. 线性校验（可融合最大索引统计；声明 V 时无需额外扫描）。
2. 每个三角形生成 3 个**令牌** `(接受序号<<2)|局部边`（3F 个 u32，约 120 MB），
   规范端点按需从三角形缓冲导出，不常驻 64 位键数组。
3. **混合两阶段分组**：先按低端点做计数分区（一遍线性散射，V 个计数/偏移），
   再在每个低端点桶内按高端点排序——小桶（≤32）插入排序，大桶回退 `std::sort`。
   结构化网格桶度有界（千万压测最大桶 212、仅 648 个桶 >64），分组仅 ~0.22 s；
   对任意病态 soups（如星形网格单桶）仍正确。
4. 单遍扫描有序令牌生成 CSR `edgeOffset[E+1]` 与 `edgeKeys[E]`，并把令牌
   原地改写为打包 `EdgeRef`。
5. 边分类与有序 ID 列表；顶点占用标记求悬空。
6. 边界边顶点 CSR + 确定性环追踪（每条边至多访问一次）。
7. 并查集（按大小合并 + 路径压缩）求面连通，两遍规范化组件 ID 并构建壳体 CSR；
   随后扫描边聚合每壳边界/非流形标志。

复杂度近似 `O(3F + Σ b_v log b_v)`（b_v 为低端点桶大小；小桶为线性），
空间 `O(F + V + E)`，全部为紧凑 flat 数组，无逐边堆对象、无哈希节点膨胀。
单线程、无全局可变状态、无第三方依赖。

## 正确性验证

- `mesh_topology_tests`（CTest）：
  - 手工用例：双三角形共边流形、三边共边非流形扇、闭合四面体 + 悬空顶点、
    双分离壳体、2×2 网格边界环、越界/重复顶点/零面积坐标拒绝与跳过、
    推断 V、C ABI 与转储往返；
  - **差分模糊**：60 个种子 ×120 组纯随机三角形汤（含大量重复顶点与小 V
    大桶回退）、40 个种子的结构化网格/四面体细分/扇缺陷组合，外加 400 组
    强化随机；每组都与独立 `std::map` 参考实现比较完整 `CanonicalReport`；
  - 总计 165 项断言、数千个拓扑实例全部一致。
- CLI 夹具测试：`tetra.obj` 成功；`bad_oob.obj`、`bad_dup.mtxt` 严格拒绝
  （CTest `WILL_FAIL`，退出码 3）。
- AddressSanitizer + UndefinedBehaviorSanitizer 构建下测试全部通过、无诊断。
- 千万级：`mt-bench fast` 与 `mt-bench base`（独立 `unordered_map` 流水线）
  产出的 `MTTOPO1` 转储经 `mt-bench compare` 逐字段比对 `COMPARE MATCH`
  （含 10,000,000 项 `componentOfFace` 与 10,000,000 项 `shellFaces`）。

## 复现压测

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./scripts/run_stress.sh build 10000000
# 结果写入 STRESS_REPORT.txt；大文件位于 ${TMPDIR:-/tmp}/mt_stress
```

也可分步：

```bash
D=${TMPDIR:-/tmp}/mt_stress; mkdir -p "$D"
./build/mt_topology_bench gen  --faces 10000000 --seed 20261211 --out "$D/m.mtm"
./build/mt_topology_bench fast "$D/m.mtm" --dump "$D/fast.dump"
./build/mt_topology_bench base "$D/m.mtm" --dump "$D/base.dump"
./build/mt_topology_bench compare "$D/base.dump" "$D/fast.dump"
```

## 适用边界

- 索引类型为 `uint32_t`（单网格 ≤ ~4.29e9 顶点引用；打包邻接字面版面号 29 位，
  支持 ≤ 5.36 亿面，远超千万目标）。
- 几何零面积检测默认精确判零；若数据含浮点噪声，可设 `Options::areaEpsilon`
  或在接入前做坐标清洗。
- 组件为单线程实现（设计目标即单核极致吞吐）；无锁、无线程依赖，
  可在引擎外层按面片批次自行并行化上层流程。
