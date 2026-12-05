跨平台磁盘镜像安全准入网关在允许用户空间或内核驱动挂载不可信的 Haiku / BeOS BFS（Be File System）磁盘镜像前，必须静态拦截恶意构造的磁盘结构漏洞。攻击者可在镜像中伪造重叠的 `block_run` 区间覆盖元数据区、构造带环的目录 B+Tree 节点指针诱发内核遍历死循环，或利用 64 位分配组（Allocation Group）偏移回绕触发堆越界读取。请为该 C++17 安全准入网关开发可嵌入的 BFS 文件系统静态漏洞检测库。

二进制磁盘格式解析范围：按小端序解析镜像字节流中的核心 BFS 结构——1）Superblock（位于偏移 512 字节处）：校验三组魔数 `magic1=0x42465331`、`magic2=0xdd121031`、`magic3=0x15b6830e`、`block_size`、`block_shift`、`num_blocks`、`used_blocks`、`inode_size`、`blocks_per_ag`、`ag_shift`、`num_ags`、`log_blocks` 及 `root_dir` 与 `indices` 块运行描述符；2）`block_run` 定位结构（8 字节：32 位 `allocation_group`、16 位 `start`、16 位 `len`），换算全局物理块号为 `(uint64_t(allocation_group) << ag_shift) + start`；3）Inode（魔数 `0x3bbe0ad9`）：包含 `inode_num`、`data_stream`（12 个直接 `block_run`、`max_direct_range`、`indirect` 块运行、`max_indirect_range`、`double_indirect` 两级块运行指针树、`max_double_indirect_range` 与 `size`）、`attributes` 扩展属性目录 `block_run` 以及内联 `small_data` 属性列表；4）目录 B+Tree 索引：由 `bplustree_header`（魔数 `0x69f6c2e8`、`node_size`、`max_number_of_levels`、`root_node_ptr`、`free_node_pointer`）与多级 `bplustree_node`（`left`/`right`/`overflow` 64 位偏移指针、`all_key_count`、`all_key_length`、对齐后的 16 位键偏移数组与 64 位值数组）组成。

攻击面检测与漏洞判定不变量：1）超级块几何一致性与 64 位回绕拦截：验证 `block_size` 为 512 至 8192 之间的 2 的幂且 `1u << block_shift == block_size`，校验 `num_ags * (1ULL << ag_shift)` 与 `num_blocks * block_size` 不发生 64 位无符号溢出且不超过输入镜像实际字节长度；2）`block_run` 越界、元数据侵入与跨区重叠检测：遍历 `root_dir`、`indices` 及所有可达 Inode 的直接、单间接与双间接 `block_run` 树，检出 `len == 0`、`allocation_group >= num_ags`、`start + len` 越出单 AG 块数或总块数、数据块侵入超级块/块位图/日志区，以及同一文件内部或不同文件之间存在物理块区间重叠的篡改镜像，同时核验 `data_stream.size` 不超过实际已映射总字节上限；3）B+Tree 环路与节点内部越界阻断：对目录 B+Tree 的根节点下行路径、`left`/`right` 兄弟链及 `overflow` 链执行图遍历，精确捕获节点指针自环或跨层环路、层深超过 `max_number_of_levels`、节点偏移未按 `node_size` 对齐，以及 `all_key_length` 与 `all_key_count * (2 + 8)` 之和越出 `node_size` 边界的缓冲区越界漏洞；4）属性目录递归环路与 `small_data` 溢出：拦截 Inode 的 `attributes` 指针回指自身或构成属性嵌套环路，并检测内联 `small_data` 条目的 `name_size + data_size` 回绕越出 `inode_size`。

检测库完全基于 C++17 标准库实现，无外部依赖，支持在 macOS 下以 `-Wall -Wextra` 零告警编译；配套自包含测试套件需提供合法微型 BFS 镜像以及覆盖超级块溢出、双间接 `block_run` 重叠、B+Tree 指针环路、节点键数组越界与属性递归环路的恶意镜像用例，验证精准告警分类与零误报放行。

---

# 实现说明：`bfsdetect` 静态准入检测库

本仓库在上述规格之上交付了一个纯 C++17、零外部依赖、可嵌入网关的 BFS 核心结构静态漏洞检测库、命令行扫描器、夹具生成器与自包含测试套件。所有多字节字段均按小端序、经边界检查的读取器解析，不使用 packed 结构体强转；所有可能回绕的运算均使用宽整数/溢出检查。

## 目录结构

- `include/bfsdetect/bfs_detect.hpp`：公开 API（`bfsdetect::scanImage`、`Report`、`Finding`、`Code` 分类枚举、`codeName`）。
- `src/bfs_detect.cpp`：检测引擎（超级块几何、`block_run` 解析与区间扫描、Inode/直接/单间接/双间接树遍历、B+Tree 图分析、属性目录图与 `small_data` 解析）。
- `src/bfs_format.hpp`：磁盘格式常量、字段偏移与小端编解码（解析器与夹具生成器共享，杜绝偏移漂移）。
- `tests/bfs_image_builder.{hpp,cpp}`：确定性合法微型镜像与 17 个单缺陷恶意镜像生成器。
- `tests/test_bfs_detect.cpp`：无第三方框架的断言测试套件（71 项检查）。
- `tools/bfs_scan.cpp`：CLI 扫描器（文本/`--json`，退出码 0/1/2）。
- `tools/bfs_fixtures.cpp`：把全部夹具写入目录的小工具。
- `CMakeLists.txt` / `Makefile`：两种构建方式，均开启 `-Wall -Wextra -Werror`。

## 构建与测试

CMake（推荐，含 CTest）：

```sh
cmake -S . -B build -DCMAKE_CXX_COMPILER=clang++
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/bfs_scan --list-codes
```

无 CMake 时可直接用 Makefile（调用 PATH 中的 `clang++`）：

```sh
make test        # 编译并运行测试套件
make all        # 构建 bfs_tests / bfs_scan / bfs_fixtures
make smoke      # 生成夹具并扫描合法/恶意镜像，打印分类码
```

在本 macOS 环境中 `/usr/bin/ar` 可能是未激活开发者目录的 xcode-select 垫片；`CMakeLists.txt` 会在 Apple 平台自动优先使用 `/Library/Developer/CommandLineTools/usr/bin/ar`（可用 `-DCMAKE_AR=...` 覆盖）。直接以 `clang++` 编译可执行文件（Makefile/测试）不经过 `ar`，不受影响。

## 嵌入 API

```cpp
#include "bfsdetect/bfs_detect.hpp"
#include <cstdint>
#include <vector>

void admit(const std::vector<std::uint8_t>& image) {
    bfsdetect::Report report = bfsdetect::scanImage(image);
    if (!report.clean()) {                 // 任一 Finding 均为阻断项
        for (const auto& f : report.findings) {
            // f.code / f.codeName（稳定机器可读 token）/ f.message
            // f.offset / f.block / f.inode / f.path / f.depth
        }
        // 网关拒绝挂载并记录分类
    }
}
```

CLI 用法：

```sh
./build/bfs_fixtures fixtures           # 写出 valid.bfs 与 bad_*.bfs
./build/bfs_scan fixtures/valid.bfs     # 输出 CLEAN，退出码 0
./build/bfs_scan --json fixtures/bad_btree_cycle.bfs   # JSON，退出码 1
./build/bfs_scan missing.bfs             # 读取失败，退出码 2
```

## 磁盘格式轮廓（本库解析的 BFS-core profile）

解析器与夹具严格遵循 `src/bfs_format.hpp` 中固化的偏移；要点：

- 超级块位于字节 `512`：三组魔数 `0x42465331 / 0xdd121031 / 0x15b6830e`；`block_size`(u32@12)、`block_shift`(u32@16)、`num_blocks`(u64@20)、`used_blocks`(u64@28)、`inode_size`(u32@36)、`blocks_per_ag`(u32@40)、`ag_shift`(u32@44)、`num_ags`(u32@48)；`log_blocks`@52、`root_dir`@60、`indices`@68，均为 8 字节 `block_run`。
- `block_run`：`u32 allocation_group`@0、`u16 start`@4、`u16 len`@6；全局块号 `(uint64_t(ag) << ag_shift) + start`。全零 run 视为“未使用槽位”，但 `len==0` 且其余字段非零的活动 run 判定为 `RUN_LENGTH_ZERO`。
- Inode（魔数 `0x3bbe0ad9`）：`inode_num`@4；`data_stream`@40，内含 12 个直接 run（96B）、`max_direct_range`、`indirect` run、`max_indirect_range`、`double_indirect` run、`max_double_indirect_range`、`size`；`attributes` run@184；内联 `small_data` 列表从 @192 开始，条目为 `u32 type + u16 name_size + u16 data_size + name + data`。
- 目录 B+Tree：`bplustree_header` 魔数 `0x69f6c2e8`，字段 `node_size`@4、`max_number_of_levels`@8、`root_node_ptr`@16、`free_node_pointer`@24（指针均为镜像内绝对字节偏移，按 `node_size` 对齐）；节点固定头为 `left/right/overflow`(u64×3)、`all_key_count`(u16@24)、`all_key_length`(u16@26)，其后为对齐的 u16 键偏移数组与 8 字节对齐的 u64 值数组。内部节点值为子节点偏移，叶节点值为 inode 号（以“非空、`node_size` 对齐且窗口在镜像内”的指针似然规则区分，避免把 inode 号误判为指针）。
- 属性目录块以魔数 `0x31445441` 开头，条目内含 `block_run nested_directory` 边，构成属性嵌套图。

## 不变量与分类码

| 分类码 | 检测的漏洞不变量 |
| --- | --- |
| `SUPERBLOCK_MAGIC` | 三组超级块魔数任一不符 |
| `INVALID_BLOCK_SIZE` | `block_size` 非 512–8192 的 2 次幂，或 `1<<block_shift != block_size`（含 shift≥32 防护） |
| `GEOMETRY_OVERFLOW` | `num_ags*(1<<ag_shift)`、`num_blocks*block_size`、AG 字节跨度的 64 位回绕或超出镜像实际长度 |
| `GEOMETRY_INCONSISTENT` | `blocks_per_ag != 1<<ag_shift` 或 `num_blocks != num_ags*ag_blocks` |
| `RUN_LENGTH_ZERO` / `RUN_AG_OUT_OF_RANGE` / `RUN_AG_EXTENT_OVERFLOW` / `RUN_GLOBAL_OUT_OF_RANGE` | run 长度为 0、AG 越界、`start+len` 超出单 AG、全局区间超出总块数/镜像 |
| `RUN_INVADES_METADATA` | 数据 run 侵入超级块/引导窗、块位图窗或日志区 |
| `RUN_OVERLAP` | 排序扫描检出同一文件内或跨文件的物理块区间重叠（Finding 同时记录双方 inode 与路径 `path`/`pathOther`） |
| `STREAM_SIZE_TOO_LARGE` | `data_stream.size` 超过直接+单间接+双间接数据 run 的映射字节上限 |
| `BTREE_MAGIC` / `BTREE_HEADER_INVALID` | B+Tree 头魔数或 `node_size` 不可用 |
| `BTREE_NODE_UNALIGNED` / `BTREE_NODE_OUT_OF_IMAGE` | 根/兄弟/overflow/子节点偏移未按 `node_size` 对齐或节点窗口越界 |
| `BTREE_KEY_ARRAY_OVERFLOW` | `all_key_length + all_key_count*(2+8) > node_size`（并叠加含固定头/对齐的精确布局检查） |
| `BTREE_CYCLE` | 指针图 DFS 着色捕获自环与跨层环；普通 `left`/`right` 互惠兄弟链不计为环 |
| `BTREE_DEPTH_EXCEEDED` | 根下行路径深度超过 `max_number_of_levels` |
| `ATTR_CYCLE` | Inode `attributes` 回指自身 inode 块，或属性目录嵌套图成环 |
| `SMALL_DATA_OVERFLOW` | `name_size+data_size`（宽运算，暴露回绕）使条目越出 `inode_size` |
| `INODE_MAGIC` / `INODE_TRUNCATED` / `TRUNCATED_STRUCTURE` / `INPUT_TOO_SHORT` | 结构魔数/截断与最小镜像长度防护 |

## 测试夹具与判定

`tests/test_bfs_detect.cpp` 以表驱动方式对每个夹具断言：包含期望分类码、该码恰好出现 1 次、整个报告恰好 1 条 Finding（精准分类、无连锁误报），并对重叠用例校验 `RunPath::DoubleData` 归属（含对手方路径）。合法镜像必须 `Report::clean()`（零误报放行），且重复扫描结果确定。

五个规定恶意用例与文件：

1. 超级块 64 位回绕：`bad_superblock_overflow.bfs`（`num_ags=2^31, ag_shift=33` 使乘积回绕）→ `GEOMETRY_OVERFLOW`。
2. 双间接 run 重叠：`bad_double_indirect_overlap.bfs`（双间接叶 run 别名本文件 `direct[0]`）→ `RUN_OVERLAP`（`double_indirect_data`）；另有跨文件版本 `bad_double_indirect_cross_file.bfs`。
3. B+Tree 指针环路：`bad_btree_cycle.bfs`（叶节点 `left` 跨层回指根节点）→ `BTREE_CYCLE`；另有自环版本 `bad_btree_self_loop.bfs`。
4. 节点键数组越界：`bad_btree_key_overflow.bfs`（`all_key_length=1005, count=2`，和 1025 > `node_size=1024`）→ `BTREE_KEY_ARRAY_OVERFLOW`。
5. 属性递归环路：`bad_attr_cycle.bfs`（嵌套属性目录 D1 的子 run 回指 D0）→ `ATTR_CYCLE`；另有 `attributes` 自指版本。

其余夹具覆盖超镜像长度、未对齐节点指针、层深超限、`small_data` 回绕、`len==0`、元数据侵入、流尺寸超限、魔数损坏与非法 `block_size`。此外已用约 50 万次随机/截断/变异扫描做崩溃冒烟，解析器对畸形输入只产生 Finding 而不越界或死循环。
