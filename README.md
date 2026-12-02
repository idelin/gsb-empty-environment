# xfsguard — 不可信 XFS v5 镜像的离线静态准入检测库

`xfsguard` 是一个纯 C++17 标准库实现的可嵌入检测库，面向云主机镜像安全准入：
在加载（mount / 导出 / 转换）来源不可信的 Linux XFS v5 磁盘镜像之前，离线核验
超级块、分配组头（AGF/AGI）、v3 inode、128 位位打包 BMAP Extent 以及
`BMAP`/`INOBT` B+Tree 元数据，识别可能触发内核越界写、死循环或跨文件物理块
共享的恶意构造。库只读取输入缓冲区，不修改镜像，不依赖任何第三方库。

## 检测覆盖与代码位置

| 检测要求 | 实现位置 |
| --- | --- |
| 大端解析主超级块 `XFSB`、v5 版本标志、`blocksize/inodesize/agblocks/agcount` 几何约束 | `include/xfsguard/format.hpp`、`src/superblock.cpp` |
| Castagnoli CRC-32C，校验时将 `sb_crc`（及各结构 CRC 字段）置零后计算 | `include/xfsguard/crc32c.hpp`、`src/crc32c.cpp` |
| 逐 AG 校验 `XAGF`/`XAGI` 魔数、版本/序号/长度、CRC、树根块号与层级高度 | `src/ag_headers.cpp` |
| v3 inode 核心（`IN` 魔数、CRC、`di_format`、`di_nextents`、`di_forkoff`）与数据/属性叉重叠、越界 | `src/inode.cpp` |
| 128 位位打包 Extent（1+54+52+21）精确解码/编码、逻辑区间递增无重叠、64 位溢出检查、`(agno,agbno)` 拆解与 AG 边界 | `include/xfsguard/extent.hpp`、`src/extent.cpp` |
| BMAP（长头/64 位兄弟指针）与 INOBT（短头/32 位指针）B+Tree：魔数、CRC、层级递减到 0、兄弟双向一致与成环检测、键区间/子指针边界、遍历上限 | `src/btree.cpp` |
| 跨全部已分配 inode 的全局物理块区间扫描：跨文件共享、覆盖 AG 头/B+Tree/inode 块等元数据保留区 | `src/conflict.cpp` |
| 公共 API、文件加载、问题码与报告 | `include/xfsguard/xfsguard.hpp`、`src/xfsguard.cpp` |
| 合法镜像与六类攻击场景的合成夹具与单元测试 | `tests/xfs_fixture.hpp`、`tests/test_xfsguard.cpp` |
| 命令行准入扫描器与样本生成器 | `tools/xfsguard_cli.cpp`、`tools/xfsguard_mksample.cpp` |

## 目录结构

```
include/xfsguard/      公共头：xfsguard.hpp / format.hpp / endian.hpp / crc32c.hpp / extent.hpp
src/                   库实现（静态库目标 xfsguard）
  xfsguard_internal.hpp  内部扫描上下文与阶段声明
  crc32c.cpp extent.cpp superblock.cpp ag_headers.cpp btree.cpp inode.cpp conflict.cpp xfsguard.cpp
tools/                 xfsguard_check（CLI）、xfsguard_mksample（合成样本）
tests/                 xfs_fixture.hpp（确定性 XFS v5 镜像构造器）、test_xfsguard.cpp（无依赖测试）
scripts/build_and_test.sh  一键配置/构建/测试
CMakeLists.txt         CMake ≥ 3.16，C++17，无外部依赖
```

## 构建与测试

要求：CMake ≥ 3.16、支持 C++17 的编译器（Apple Clang / GCC / Clang）。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
# 或直接运行测试二进制
./build/xfsguard_tests
# 一键脚本（自动探测可用编译器，macOS 上会回退到 Command Line Tools 的 ar）
./scripts/build_and_test.sh
```

`ctest` 注册了 7 个用例：单元测试、样本生成，以及 CLI 对合法镜像（退出 0）和
`fork_overlap`/`sibling_cycle`/`phys_overlap`/`meta_overlap` 恶意样本
（`WILL_FAIL`，CLI 以退出码 1 拒绝）的端到端校验。

### 必测场景映射

`xfsguard_tests` 共 11 个测试函数、76 条断言，题目要求的六类场景均有独立断言：

1. **合法 XFS v5 镜像**：`test_valid_image`（2 AG、4 个 inode、7 条 extent、
   INOBT/BMAP 树，全部 CRC 通过，报告 `clean`）。
2. **CRC-32C 置零计算校验**：`test_crc32c`（已知向量 `"123456789" → 0xE3069283`、
   独立逐位实现交叉验证、零字段副本比对）与 `test_crc_tamper_detection`
   （分别篡改 SB/AGF/AGI/inode/BMAP/INOBT 后均报对应 `*_CRC_MISMATCH`）。
3. **`di_forkoff` 叉区重叠**：`test_forkoff_overlap`（`di_forkoff=16` 使 10 条
   内联 extent（160 字节）越过属性叉起点 128 → `INODE_FORK_OVERLAP`；
   `forkoff=24` 对照通过；`forkoff=255` → `INODE_FORK_OUT_OF_BOUNDS`）。
4. **128 位位域边界溢出**：`test_extent_bitfields`（全 1 记录解码为
   `state=1/off=2^54-1/block=2^52-1/count=2^21-1`、跨 `l0/l1` 分界的
   startblock 手工字节向量）与 `test_bitfield_boundary_overflow_scan`
   （最大物理块号拆解后超出 AG 几何 → `EXTENT_PHYS_OUT_OF_AG`）。
5. **B+Tree 兄弟指针成环**：`test_btree_sibling_cycles`（BMAP 长头与 INOBT
   短头各构造 A↔B 闭环 → `BTREE_SIBLING_CYCLE`；单向不一致 →
   `BTREE_SIBLING_MISMATCH`；层级跳变 → `BTREE_LEVEL_BAD`）。
   另有 `test_deep_btree_levels` 构造两级外部 BMAP/INOBT 节点（maxrecs 固定区
   指针、层级逐级递减、兄弟链一致）的合法深层树，覆盖节点路径而非仅有单叶。
6. **跨 inode 物理块重叠**：`test_physical_conflicts`（inode 130 与 128 的
   extent 同指 `ag0b[32,34)` → `PHYS_BLOCK_CONFLICT` 并定位双方；
   extent 指向 AGF 块 `ag0b1` → `METADATA_REGION_OVERLAP`）。

## 命令行用法

```bash
./build/xfsguard_check [--json] <xfs-v5-image>
./build/xfsguard_mksample <输出目录>     # 生成 valid.xfs 与 12 个攻击/对照样本
```

退出码：`0` 表示未发现 Error 级问题（准入接受）；`1` 表示发现元数据违规
（拒绝）；`2` 表示用法或文件读取错误。文本报告给出几何、统计与每条问题的
稳定错误码（如 `BTREE_SIBLING_CYCLE`）及 `ag:b` 定位；`--json` 输出便于
准入宿主集成。

## 嵌入 API

```cpp
#include "xfsguard/xfsguard.hpp"

xfsguard::Options options;            // 可关闭 CRC、设置遍历上限等
xfsguard::Report report =
    xfsguard::scanImage(image_ptr, image_size, options); // 只读缓冲
// 或 xfsguard::scanFile("/path/to/image.xfs");

if (!report.clean) {                  // 存在 Error 级问题
    for (const auto& issue : report.issues) {
        // issue.code / issue.codeName / issue.message
        // issue.agno / issue.agbno / issue.offset 精确定位
    }
    for (const auto& conflict : report.conflicts) { ... }
    // report.summary() 例如 "REJECT: 3 error(s), ..."
}
```

也可将 `xfsguard` 静态库与 `include/` 目录直接嵌入宿主；核心扫描面向内存缓冲
（推荐对大镜像 `mmap` 后调用 `scanImage`，避免整文件读入）。

## 关键格式约定

- 所有多字节字段均为大端；库不做宿主结构体重解释，全部经显式 BE 加载器访问，
  从根上避免对齐/字节序问题。
- 超级块 CRC 覆盖首个 512 字节扇区，`sb_crc @0xA0` 计算时置零；
  AGF `agf_crc @0xD0`、AGI `agi_crc @0x138`、v5 短 B+Tree 头 `bb_crc @52`
  （头长 64）、v5 长 BMAP 头 `bb_crc @60`（头长 72），CRC 均覆盖整个
  `sb_blocksize` 块；inode CRC 位于核心 `0x6C`，覆盖整个 `sb_inodesize` 槽。
- 128 位 Extent 按 MSB 优先位流打包为两个 BE u64：
  `state = l0>>63`；`startoff = (l0>>9) & ((1<<54)-1)`；
  `startblock = ((l0&0x1FF)<<43) | (l1>>21)`；
  `blockcount = l1 & ((1<<21)-1)`。
- INOBT 使用短头（`IABT`/`IAB3`，u32 AG 相对兄弟/子指针，叶子记录 16 字节
  `xfs_inobt_rec`）；BMAP 使用长头（`BMAP`/`BMA3`，u64 文件系统线性块号
  兄弟/子指针，节点指针按 `maxrecs*keySize` 固定区定位）。
- `di_forkoff` 以 8 字节为单位、相对 v3 核心（176 字节）之后的 literal area
  起点；数据叉与属性叉边界据此核验。
- 物理块统一按 `agno = fsb / sb_agblocks`、`agbno = fsb % sb_agblocks`
  拆解，并校验区间不跨越 AG 边界。

## 安全工程说明

- 所有磁盘访问先做长度/边界检查；任何畸形长度、计数、层级、指针都只产生
  结构化 Issue 并继续扫描，不会越界读或崩溃；顶层捕获异常并标记 `INTERNAL_ERROR`。
- B+Tree 遍历与兄弟链跟随均有 visited 集合、深度/块数上限（`Options::maxBtreeBlocks`），
  可终止恶意环路，避免准入宿主被死循环拖垮。
- 全局冲突扫描使用按 AG 分组的扫描线 + 元数据区间合并，输出冲突区间与双方
  inode/fork 标签，可直接用于准入拒绝与取证定位。
- 本库是**静态离线核验器**：不挂载镜像、不解析目录项/属性值内容、不做修复；
  覆盖范围为题述的超级块/AG 头/inode/Extent/B+Tree/物理块冲突面。
