# jfsverify — IBM JFS 取证一致性核验库（C++17）

纯 C++17 标准库实现的 IBM JFS（Journaled File System，Linux JFS2 盘上格式）
磁盘镜像取证核验库。它对超级块、XTree（Extent B+ 树）与 BMap/DMap
（块分配位图 + 四级二进制伙伴汇总树 `stree`）做全量、有界、防循环的
一致性验证，专门识别畸形 XTree 与分配位图联合造假（地址越界、叶链表
成环、汇总树失配、已分配扩展区在 dmap 中显示空闲、跨 inode 物理重叠等）。

除 C++17 标准库外不依赖任何第三方库；构建系统为 CMake（≥ 3.16）。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
```

产物：

- `build/libjfsverify.a` — 核验静态库（头文件在 `include/jfsverify/`）。
- `build/jfsverify_cli` — 命令行核验工具。
- `build/jfsverify_tests` — 34 个单元测试（自研极简注册式框架，无外部依赖）。

在 Apple 主机上若 `/usr/bin/ar`、`/usr/bin/ranlib` 是失效的 Xcode-select
垫片，`CMakeLists.txt` 会自动改用 `/Library/Developer/CommandLineTools/usr/bin`
下的真实工具；Linux 等环境直接使用 PATH 中的 `ar`。

## CLI 用法

```sh
jfsverify_cli <image> \
  [--root <xtroot_t 字节偏移>]... \
  [--dmap <dmap 页所在块>:<位图首块>]... \
  [--dmap-words 8] [--dmap-levels 4] \
  [--block-size 4096] [--primary-sb 32768] [--backup-sb 61440] \
  [--no-backup]
```

退出码：`0` 全部通过；`1` 发现一致性错误；`2` 用法/加载错误。

示例（与单元测试同一套合法三级树镜像布局）：

```sh
jfsverify_cli sample.img --root 0x40080 --dmap 16:256
```

## 库 API 速览

```cpp
#include "jfsverify/verifier.hpp"

jfsverify::VerificationPlan plan;          // 超级块位置、inode 内联根、dmap 位置
plan.trees.push_back({/*inode=*/2, /*root_image_offset=*/0x40080});
plan.dmaps.push_back({/*page_block=*/16, /*base_block=*/256,
                      jfsverify::DmapGeometry{8, 4}});

std::vector<std::uint8_t> bytes;
std::string load_error;
jfsverify::Report report;
bool ok = jfsverify::verify_image_file("image.img", plan, report, load_error);
std::cout << report.format();              // 每条问题含稳定错误码与上下文
```

也可以只调用分层 API：`parse_superblock` / `verify_superblocks`、
`verify_xtree_root` + `ExtentIndex::check_overlaps`、`parse_dmap` /
`verify_dmap_self` / `verify_extent_allocation`。

## 核验规则与盘上格式

所有多字节字段均按小端序、显式边界检查读取；任何结构读取越界都产出诊断
而不是越界访问。

**超级块**（`include/jfsverify/superblock.hpp`）
- 主超级块固定在字节偏移 `32768`（32 KiB 保留区，魔数 `"JFS1"`）；
  备用超级块默认在 `61440`（Linux `SUPER2_B = 120 * 512`）。
- 解析 `s_version`、`s_size`（u64，聚合块数）、`s_bsize`（u32）、
  `s_l2bsize`（u16）、`s_l2bfactor`、`s_pbsize`/`s_l2pbsize`、
  `s_agsize`（u32 @0x20）。
- 校验 `s_bsize` 为 512..65536 的二次幂且 `s_l2bsize == log2(s_bsize)`；
  主/备副本逐项比对 `s_bsize`、`s_l2bsize`、`s_size`、`s_agsize`（及
  magic/version），不一致即 `SB_BACKUP_MISMATCH`。

**XAD 编码**（`include/jfsverify/xad.hpp`、`src/xad.cpp`）

`xad_t` 为 16 字节：`flag@0`、保留 `@1..2`、`off1@3`（40 位逻辑偏移高 8 位）、
`off2@4`（LE u32，低 32 位）、`len_addr@8`（LE u32：低 24 位为 `len`，
高 8 位 `addr1` 为 40 位物理地址最高 8 位）、`addr2@12`（LE u32）。
拼接：`logical = (off1 << 32) | off2`；
`len = len_addr & 0xFFFFFF`；
`phys = ((len_addr >> 24) << 32) | addr2`。该位拆分与内核
`PXDlength/PXDaddress` 的掩码编码一致。

**XTree 节点**（`include/jfsverify/xtree.hpp`、`src/xtree.cpp`）

- `xtroot_t`/`xtpage_t` 是 `{ xtheader header; xad_t xad[N]; }` 联合体：
  32 字节头（`next@0`、`prev@8`、`flag@16`、`nextindex@18`、
  `maxentry@20`、`self pxd@24`）与槽 0/1 重叠，故有效条目从槽 `XTENTRYSTART=2`
  开始；内联根容量 `XTROOTMAXSLOT=18`（288 字节），外部页容量
  `XTPAGEMAXSLOT=256`（4096 字节）。
- `header.flag`：`BT_ROOT=0x01`、`BT_LEAF=0x02`、`BT_INTERNAL=0x04`、
  `DXD_INDEX=0x80`；校验根必须带 `BT_ROOT`、外部页不得带 `BT_ROOT`、
  叶/内部位不得同时缺失或同时置位、未知位告警。
- `nextindex >= 2`、`nextindex <= maxentry <= 槽容量`，否则
  `BAD_NEXTINDEX` / `SLOT_COUNT_EXCEEDED`。
- 多级遍历带深度上限（默认 16）、每 inode 节点预算（默认 4096）与
  已访问节点键集合：结构指针回指/成环触发 `STRUCTURAL_CYCLE`，
  预算耗尽触发 `NODE_BUDGET_EXCEEDED`，从根本上避免死循环。
- 节点内规则：逻辑键严格递增（`KEY_ORDER_VIOLATION`）；叶节点区间
  `[off, off+len)` 不得重叠（`EXTENT_OVERLAP_IN_NODE`）、长度非零；
  物理区间用 64 位Checked加法，校验不超过 `s_size` 与镜像字节范围
  （`XAD_PHYSICAL_OVERFLOW` / `XAD_ADDRESS_SPACE_EXCEEDED` /
  `XAD_PHYSICAL_OUT_OF_IMAGE`）。
- 父分隔键界：内部节点条目键即子节点起始键，子树全部键/区间必须落在
  父节点给定时的 `[separator_i, separator_{i+1})`（末子节点继承祖父上界），
  且子节点首键必须等于父分隔键（`CHILD_KEY_OUT_OF_BOUNDS` /
  `SEPARATOR_KEY_MISMATCH`）；子页块地址必须可翻译并完整读取 4096 字节
  （`CHILD_NODE_OUT_OF_RANGE`）。
- 叶链表：按结构遍历得到的叶节点逻辑键排序，逐节点核对 `next/prev` 与
  规范后继/前驱一致（`LEAF_CHAIN_LINK_MISMATCH` /
  `LEAF_CHAIN_TERMINATOR_INVALID`），再用独立 visited 集合 + 步数预算沿
  `next` 显式走链，任何回访即 `LEAF_CHAIN_CYCLE`；断链/目标缺失/链不完整
  分别报 `LEAF_CHAIN_TARGET_MISSING` / `LEAF_CHAIN_INCOMPLETE`。
- 跨 inode：收集全部活跃叶数据扩展区物理区间，排序后两两扫描重叠，
  区分跨 inode / 同 inode 跨节点（`PHYSICAL_EXTENT_OVERLAP`）；并检查数据
  区间不得侵入超级块、dmap 页、xtroot/xtpage 等元数据范围
  （`EXTENT_HITS_METADATA`）。

**DMap / BMap**（`include/jfsverify/dmap.hpp`、`src/dmap.cpp`）

- dmap 叶页面布局：16 字节头（`nblocks@0`、`nfree@4`、`flags@8`），
  随后持久化位图字数组、工作位图字数组（各 `words` 个 LE u32，
  bit=1 表示已分配），最后是 `levels` 级二进制伙伴汇总树 `stree`
  （堆序 LE u16 节点）。默认几何 `words=8, levels=4`：8×32=256 块，
  树 15 个节点、8 个叶节点，每个叶节点恰好对应一个 32 位位图字。
- `compute_dmap_stree` 对每个树节点所覆盖的位图区间精确计算最长连续
  空闲（0 位）游程；`verify_dmap_self` 逐项比对盘上 `stree`
  （`DMAP_STREE_MISMATCH`，含节点号/期望值/实际值）、复核 `nfree`
  （`DMAP_NFREE_MISMATCH`）、比对工作/持久化两份位图
  （`DMAP_BITMAP_COPY_DIVERGED`）与几何（`DMAP_BAD_GEOMETRY`）。
- 分配交叉核验：每条 XTree 叶扩展区的每个物理块都定位覆盖它的 dmap
  （`[base_block, base_block+nblocks)`），无覆盖报 `DMAP_BLOCK_UNCOVERED`，
  位图为空闲报 `DMAP_BLOCK_FREE_REFERENCE`（含首个空闲块号与空闲计数）。

## 测试覆盖

`tests/` 下 34 个用例，其中任务要求的五类场景均有端到端用例
（`tests/test_end_to_end.cpp`，镜像由 `tests/fixture_builder.hpp` 合成）：

- `E2E_LegalThreeLevelXTree_AndDmap_FullVerificationPasses` — 合法三级
  XTree（内联根=内部节点 → 2 个外部内部页 → 4 个叶页 + 全局叶链）与
  自洽 dmap，零错误通过。
- `E2E_Scenario_40BitConcatenatedAddressOutOfBounds_Detected` — 内联根中
  `addr=0xFFFFFFFFFF` 的 40 位拼接地址越界，报
  `CHILD_NODE_OUT_OF_RANGE` / `XAD_PHYSICAL_OUT_OF_IMAGE`。
- `E2E_Scenario_LeafLinkedListCycle_Detected` 与
  `E2E_Scenario_LeafChainBidirectionalRing_Detected` — 叶链回指成环与
  双向闭环，报 `LEAF_CHAIN_CYCLE`。
- `E2E_Scenario_BuddySummaryTreeMismatch_Detected` — 篡改 stree 根节点，
  报 `DMAP_STREE_MISMATCH`。
- `E2E_Scenario_FreeBlockIllegalReference_Detected` — 清空某已引用块的
  分配位并重建自洽 stree，报 `DMAP_BLOCK_FREE_REFERENCE`（首个空闲块=260）。

另有超级块解析/主备不一致/魔数错误/截断、XAD 位拼接往返、键序/重叠/
父界/`nextindex` 上限/结构环/跨 inode 重叠、stree 精确游程（含跨字
边界）、dmap 截断/几何错误等单元测试。测试在 ASan+UBSan 下与 1930 次
截断/随机/变异镜像模糊调用中均无崩溃或 sanitizer 报告。

## 目录结构

```
include/jfsverify/   公共头：byte_image diagnostics superblock xad xtree dmap verifier
src/                 对应实现 + cli_main.cpp（jfsverify_cli）
tests/               jv_test.hpp 极简测试框架、fixture_builder.hpp 镜像构造器、
                     test_main.cpp 与 test_superblock/test_xtree/test_dmap/test_end_to_end
docs/task-brief.md   原始任务书归档
CMakeLists.txt       静态库 jfsverify、CLI、jfsverify_tests 与 ctest
```

## 设计说明

- 库只接收字节视图与 `VerificationPlan`（各结构在镜像中的位置/几何），
  不依赖真实设备或文件系统挂载，适合离线取证与回放。
- 所有恶意输入路径均有界：槽位计数按联合体容量封顶、树深度/节点数/链长
  有预算、指针解引用前全部做镜像边界与 64 位溢出检查。
- 诊断使用稳定的 `IssueCode` 枚举与 `code_name` 字符串，便于取证管线
  程序化判定与报告归档。
