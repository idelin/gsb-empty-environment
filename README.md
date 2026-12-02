# ufs2_audit — UFS2 存储准入结构核验库（C++17，零第三方依赖）

面向嵌入式 BSD 存储安全网关的只读挂载前审计组件：对**原始 UFS2（Berkeley FFS2）磁盘切片**执行超级块/柱面组结构完整性校验、CRC-32C 校验、inode 与三级间接块指针的边界审计、全局块引用对账与位图一致性核查。仅使用 C++17 标准库，可直接嵌入准入宿主，也提供命令行闸门工具。

## 威胁模型与审计目标

仅校验 UFS2 超级块魔数 `0x19540119` 不足以安全挂载外来映像。精心构造的畸形镜像可通过以下方式破坏内核缓冲区隔离：

- 跨活跃 inode 共享同一物理块（引用计数/缓冲区别名冲突）；
- 间接块自环、父子环或跨层环路导致遍历失控；
- 64 位有符号块号为负、超出 `fs_size`、未按块对齐或指向超级块/柱面组元数据区；
- inode 引用了柱面组空闲片位图中标记为空闲的“幽灵块”；
- 超级块 `fs_ckhash`（CRC-32C）失配或柱面组头魔数/索引/位图偏移异常。

本库在用户态完整复现挂载前的关键一致性检查，任何 `Error`/`Critical` 级发现都会使准入判决为拒绝。

## 目录结构

```
include/ufs2_audit/ufs2_audit.hpp  公共 API：AuditReport / Finding / auditBytes / auditFile
src/crc32c.cpp                     CRC-32C（Castagnoli）软件实现 + 标准校验向量
src/ufs2_codec.hpp                 规范偏移常量、字节序读写、越界安全 ByteView
src/auditor.cpp                    审计引擎：SB/CRC/CG/inode/间接树/全局对账
src/cli.cpp                        ufs2_audit 命令行准入工具（文本 / --json）
tests/ufs2_image_builder.hpp       合成 UFS2 镜像构建器与全部异常场景工厂
tests/test_main.cpp                内置断言测试（68 项检查）+ --gen-fixtures
CMakeLists.txt                     CMake 构建：静态库 + CLI + 测试 + ctest 端到端
build.sh                           一键配置/构建/ctest 脚本
Makefile                           无 CMake 时的直接 make 构建与测试
```

## 构建与测试

要求：支持 C++17 的编译器（clang++/g++）；CMake ≥ 3.16（使用 `build.sh` 时）。无任何第三方依赖。

```bash
# 方式一：CMake + build.sh（推荐）
./build.sh                 # 配置到 ./build，构建并运行 ctest
BUILD_DIR=out ./build.sh   # 自定义构建目录
SKIP_TESTS=1 ./build.sh    # 仅构建

# 方式二：纯 Makefile
make test                  # 编译库/CLI/测试，运行 68 项检查与 CLI 夹具检查
make                       # 仅构建 build-make/ufs2_audit_cli 与测试二进制

# 方式三：手动 CMake
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

macOS 无头沙箱中若 `/usr/bin/ar` 触发 xcode-select 垫片错误，`build.sh` 会自动把 `/Library/Developer/CommandLineTools/usr/bin` 置于 `PATH` 前并显式固定 `CMAKE_AR`；使用 Makefile 时可自行 `export PATH=/Library/Developer/CommandLineTools/usr/bin:$PATH`。

## 命令行用法

```bash
build/ufs2_audit_cli <raw-ufs2-slice.img> [--json]
```

退出码：`0` 审计通过且准予准入；`3` 审计发现 Error/Critical（拒绝）；`2` 用法或镜像读取失败。`--json` 输出机器可读报告（含稳定的 finding 代码）。

```bash
./build/ufs2_audit_cli tests 生成的夹具或任意原始 UFS2 切片.img
```

测试夹具可由 `./build/ufs2_unit_tests --gen-fixtures <dir>` 生成（5 个必需场景 + 大端/256KiB/父子环等额外场景，每个为 4 MiB 自洽镜像）。

## 库 API

```cpp
#include "ufs2_audit/ufs2_audit.hpp"
using namespace ufs2audit;

AuditOptions opts;                 // 可选扫描上限
AuditReport report = auditFile("/path/to/image.img", opts);
// 或对内存切片审计：auditBytes(ptr, size) / auditBytes(vector)

if (isAdmitted(report)) { /* 可进入只读挂载流程 */ }
for (const Finding& f : report.findings) {
    // f.code (FindingCode)、f.severity、f.message、f.block/inode/cg/byte_offset
}
std::cout << report.text();        // 与 CLI 相同的人类可读报告
```

稳定 finding 代码包括：`UFS_SUPERBLOCK_NOT_FOUND`、`UFS_GEOMETRY_INVALID`、`UFS_SUPERBLOCK_CRC_MISMATCH`、`UFS_CG_MAGIC_INVALID`、`UFS_CG_INDEX_GAP`、`UFS_CG_OFFSET_OUT_OF_RANGE`、`UFS_CG_RANGE_OVERLAP`、`UFS_BITMAP_RANGE_INVALID`、`UFS_INODE_TABLE_OUT_OF_BOUNDS`、`UFS_POINTER_NEGATIVE`、`UFS_POINTER_OUT_OF_RANGE`、`UFS_BLOCK_NOT_ALIGNED`、`UFS_BLOCK_IN_RESERVED_AREA`、`UFS_INDIRECT_CYCLE`、`UFS_INDIRECT_BLOCK_UNREADABLE`、`UFS_CROSS_INODE_BLOCK_CONFLICT`、`UFS_GHOST_BLOCK_FREE_BITMAP`。

## 磁盘布局与偏移约定

所有偏移均经 FreeBSD `sys/ufs/ffs/fs.h`、干净室 UFS 解析器与 UFS 畸形镜像 PoC 的 `offsetof` 交叉核对。块号（`ufs2_daddr_t`）为**片（fragment，单位 `fs_fsize`）编号**，以有符号 64 位存储。

| 结构 | 字段 | 偏移 | 说明 |
| --- | --- | --- | --- |
| 超级块 | 候选基址 | `65536` / `262144` | `SBLOCK_UFS2` / `SBLOCK_PIGGY`（64 KiB / 256 KiB） |
| `struct fs` | `fs_ncg`/`fs_bsize`/`fs_fsize` | `44`/`48`/`52` | 经典几何前缀 |
| `struct fs` | `fs_size`（总片数） | `36` | 32 位前缀；缺省回退 `fs_ncg*fs_fpg` |
| `struct fs` | `fs_ipg`/`fs_fpg` | `136`/`140` | 每 CG inode 数 / 每 CG 片数 |
| `struct fs` | `fs_ckhash` | `1304 (0x518)` | CRC-32C，计算前置零 |
| `struct fs` | `fs_magic` | `1372 (0x55C)` | `0x19540119`，按 magic 字节判定 LE/BE |
| `struct cg` | `cg_magic` | `+4` | `0x090255`（`CG_MAGIC`） |
| `struct cg` | `cg_cgx` | `+12` | 必须等于 CG 序号 |
| `struct cg` | `cg_btotoff`/`cg_boff`/`cg_iusedoff` | `+84`/`+88`/`+92` | 相对 CG 头起始的字节偏移 |
| `ufs2_dinode` | `di_mode` | `+0` (u16) | `IFMT` 非零视为活跃 inode |
| `ufs2_dinode` | `di_db[12]` | `+112` | 12 个直接块（i64 片号） |
| `ufs2_dinode` | `di_ib[3]` | `+208` | 单/双/三重间接根 |

柱面组 `g` 起始片为 `g * fs_fpg`（字节 `g*fs_fpg*fs_fsize`）；inode `ino` 属于 `cg = ino / fs_ipg`，组内槽位 `ino % fs_ipg`，inode 表位于 CG 内 `fs_iblkno*fs_fsize`。片位图（`cg_boff`）约定**位置 1 = 空闲**；inode 位图（`cg_iusedoff`）位置 1 = 已用。

CRC-32C 采用标准 Castagnoli 参数（反射多项式 `0x82F63B78`，init/xorout `0xFFFFFFFF`，校验向量 `crc32c("123456789")=0xE3069283`）。校验时复制 8 KiB 超级块窗口、将 `fs_ckhash` 四字节置零后计算，并对 `fs_sbsize`/1376/4096/8192 等覆盖长度做容忍比对；本项目自建镜像统一按 8192 字节窗口计算。

## 审计流程

1. **定位超级块**：在 64 KiB、256 KiB 候选处优先读取偏移 1372 的 magic 并判定字节序；失败则在 8 KiB 窗口内有界扫描 magic，并用几何约束（`fs_fsize`/`fs_bsize` 为 2 的幂、`1 ≤ bsize/fsize ≤ 8`、计数非零且乘积不溢出）选出可信超级块。
2. **CRC 校验**：置零 `fs_ckhash` 后计算 CRC-32C 并与存储值比对；失配报 `UFS_SUPERBLOCK_CRC_MISMATCH`（Critical），审计继续以收集全部异常。
3. **柱面组审计**：逐组校验 magic、`cg_cgx` 连续性、三个元数据数组（`cg_btot`、片位图、inode 位图）的偏移与长度是否落在 `fs_bsize` 组头块内，且区间两两不重叠。
4. **inode 与间接树遍历**：扫描全部 `fs_ncg*fs_ipg` 个 256 字节 dinode（带总量上限）；对 12 直接指针与三级间接根做递归 DFS（单/双/三重层级），每个非零 64 位有符号指针依次检查：负值、`b < fs_size` 与 CG 空间、`b % (bsize/fsize) == 0` 块对齐、是否落入超级块窗口或 CG 元数据前缀等保留区。
5. **环路阻断**：DFS 维护当前父路径栈，任何指回栈上祖先的边（自环、父子环、跨层环）立即报 `UFS_INDIRECT_CYCLE` 且不递归；另有全局已展开集合与指针槽/ inode 扫描上限，对恶意放大镜像 fail-closed。
6. **全局对账**：所有合法引用进入 `块号 → {inode, 槽位类型}` 全局表；同一物理块被 ≥2 个活跃 inode 引用报 `UFS_CROSS_INODE_BLOCK_CONFLICT`；每个被引用块再对照所属 CG 片位图，位标记空闲则报 `UFS_GHOST_BLOCK_FREE_BITMAP`。

## 测试覆盖

`tests/test_main.cpp` 内置零依赖断言运行器（68 项检查，ASan+UBSan 下同样通过），必需的五个场景均有端到端夹具与 ctest/CLI 验证：

| 要求场景 | 工厂/测试 | 断言的 finding |
| --- | --- | --- |
| 合法三级间接文件 | `makeLegalTripleImage` / `testLegalTripleIndirect` | 零 finding、CRC OK、15 个唯一被引用块、准予准入 |
| 超级块 CRC-32C 失配 | `makeCrcMismatchImage` | `UFS_SUPERBLOCK_CRC_MISMATCH`，拒绝 |
| 间接块成环 | `makeCycleImage`（自环）、`makeParentChildCycleImage`（A↔B） | `UFS_INDIRECT_CYCLE` |
| 跨 inode 块冲突 | `makeCrossInodeConflictImage`（inode 2/3 共享块 24） | `UFS_CROSS_INODE_BLOCK_CONFLICT`，消息含两个 inode |
| 位图状态矛盾 | `makeGhostBitmapImage`（引用块被置为空闲位） | `UFS_GHOST_BLOCK_FREE_BITMAP` |

额外覆盖：CRC-32C 标准向量、非法几何（比率 32）、CG 索引断层与 magic 损坏、负/越界/未对齐/保留区指针、大端镜像、256 KiB 超级块位置、缺失文件与截断镜像、JSON/文本输出。CMake ctest 共 8 项（单元测试 + 夹具生成 + 5 个 CLI 场景 + `--help`）全部通过。

## 范围与假设

- 输入为**原始 UFS2 切片**（分区基址为 0）；若镜像是带 BSD disklabel/GPT 的整盘，调用方需先按分区偏移切出 UFS2 分区（参考同类取证工具的 sector-16/8192 基址约定）。
- 面向静态准入审计，不解析目录项/文件名、不做修复或挂载；重点是结构与指针边界一致性。
- 所有读取均经边界检查；扫描规模设有可配置上限，默认值面向网关小型切片，超大镜像可通过 `AuditOptions` 调整。
