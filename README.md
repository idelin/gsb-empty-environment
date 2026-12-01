# btrfs-guard — 不可信 Btrfs 镜像挂载前安全核验库

`btrfs-guard` 是一套可嵌入云主机容器镜像挂载审批器的**纯 C++17、零第三方依赖**
Btrfs 原始镜像安全核验库。它直接解析 Btrfs 磁盘字节流，在镜像交给宿主机内核
挂载之前，阻断恶意构造的 Superblock、Chunk 映射与 B-Tree 节点，防范内核侧的
越界读、无限递归/环路、共享子块双重释放以及跨 Chunk 物理越界。

内置纯 C++17 实现的 **CRC32C（Castagnoli）** 与 **SHA-256**，所有解析均为
小端显式解码 + 边界检查，不依赖任何打包结构体对齐假设。全部目标以
`-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译通过。

## 核验流水线

`btrfs_guard::verifyBuffer()` / `verifyFile()` 按以下阶段执行，任一阶段发现
问题都会记录为 `Finding` 并最终返回 `accepted=false`（尽量收集多条证据）：

1. **镜像与 Superblock（物理偏移 `0x10000`，长度 `0x1000`）**
   - 校验 8 字节魔数 `_BHRfS_M`（偏移 `0x40`）。
   - 读取 `csum_type`（偏移 `0x8BC`，le16）：仅实现并接受 `0=CRC32C`、
     `2=SHA-256`；`1=xxHash`、`3=BLAKE2b` 等一律 fail-closed
     （`SB_CSUM_TYPE_UNSUPPORTED`）。
   - `nodesize`（`0x8C`）与 `sectorsize`（`0x88`）必须是 `[4096, 65536]`
     内的 2 的幂，且 `nodesize >= sectorsize`。
   - `sys_chunk_array_size`（`0x98`）必须 `<= 2048`。
   - 对 `[0x20, 0x1000)` 重算校验和，与 Superblock 前 32 字节 `csum` 做
     **常量时间**比较（CRC32C 以 le32 存放于前 4 字节、其余补零）。
2. **Chunk 映射表**
   - 顺序解析 Superblock 内 `sys_chunk_array` 的 `btrfs_disk_key +
     btrfs_chunk + stripe[]`，建立引导映射。
   - 经引导映射读取 Chunk Tree 根节点，遍历其叶子中所有
     `BTRFS_CHUNK_ITEM_KEY`（type=200）条目，合并全部 Chunk。
   - 每个 Chunk 校验：`logical_start + length` 的 u64 溢出；逻辑区间与已有
     区间任意重叠（`CHUNK_LOGICAL_OVERLAP`）；stripe 数组几何与每条 stripe
     可达物理范围（SINGLE/DUP/RAID1 为整段线性副本，RAID0 按 stripe 交错
     公式计算）不得超出镜像总字节（`CHUNK_PHYSICAL_OOB`）。
   - `sys_chunk_array` 与 Chunk Tree 对同一引导 Chunk 的**完全一致**重复
     声明视为幂等去重；字段不同的重叠仍判攻击。
3. **B-Tree 逐层遍历（Chunk Tree 与 Root Tree）**
   - 迭代 DFS + 三色着色，天然终止并精确区分：回边/祖先环路
     （`TREE_CYCLE`）与同一子块被多个父指针共享（`TREE_SHARED_BLOCK`，
     对应双重释放风险）；另有深度硬上限兜底。
   - 每个节点（`nodesize` 字节）校验：头部 `csum`（覆盖 `[32, nodesize)`，
     常量时间比较）、`fs_uuid` 与 Superblock 一致、头部 `bytenr` 与指针
     目标逻辑地址自指一致、`level < 8`、根层级与父子层级连续、
     `nritems` 不超过 `(nodesize-101)/25`（叶子）或
     `(nodesize-101)/33`（内部节点）容量。
   - 叶子中每个 `btrfs_item`（25 字节：17 字节 key + `offset` u32 +
     `size` u32，`offset` 为节点内绝对偏移）校验：数据区
     `[offset, offset+size)` 不越出节点（`LEAF_ITEM_OUT_OF_BOUNDS`）、
     不侵入 `[101, 101+nritems*25)` 的 item 头数组
     （`LEAF_ITEM_HEADER_OVERLAP`）、所有数据区两两严格不重叠
     （`LEAF_ITEM_OVERLAP`）。
   - 所有节点读取都先经逻辑→物理映射并做 `physical + nodesize <= image`
     边界检查，任何畸形输入都不会导致库自身越界访问（已通过
     ASan+UBSan 19,000 组随机/变异/截断输入 fuzz）。

## 目录结构

```
include/btrfs_guard/btrfs_guard.hpp   # 主 C++17 API：Report/Finding/Stats
include/btrfs_guard/c_api.h            # 可选 extern "C" 嵌入接口
src/btrfs_format.hpp                   # Btrfs 磁盘格式常量与偏移
src/byte_codec.hpp                     # 小端解码、边界 ByteSpan、溢出工具
src/checksums.hpp / checksums.cpp      # 内置 CRC32C 表与 SHA-256
src/image_source.hpp / .cpp            # BufferImage / FileImage(pread)
src/chunk_map.hpp / chunk_map.cpp      # 逻辑→物理映射表与全部区间校验
src/tree_walker.hpp / tree_walker.cpp  # B-Tree DFS、节点/叶子校验、环路检测
src/verifier.cpp                       # 四阶段编排与 verifyBuffer/verifyFile
src/report.cpp                         # 文本 / JSON 报告渲染
src/c_api.cpp                          # C ABI 实现
tools/btrfs_approve.cpp                # 挂载审批 CLI
tools/btrfs_fixture.cpp                # 合成镜像生成器（测试/演练用）
tests/btrfs_fixture.hpp                # 高保真最小 Btrfs 镜像构造器
tests/test_btrfs_guard.cpp             # 23 组单元测试（含全部要求场景）
Makefile                               # 严格标志构建 / 测试 / ASan / 夹具
CMakeLists.txt                         # 同等构建（库 + CLI + 夹具 + ctest）
```

## 构建

```sh
make                 # 构建 build/libbtrfsguard.a、btrfs-approve、
                     # btrfsguard_tests、btrfs-fixture
make test            # 构建并运行单元测试（退出码即测试结果）
make asan            # ASan+UBSan 构建并运行测试
make fixtures        # 在 build/fixtures/ 生成全部合规/攻击样例镜像
make clean
```

或使用 CMake：

```sh
cmake -S . -B build && cmake --build build -j
ctest --test-dir build --output-on-failure
```

编译参数与任务要求一致：
`-std=c++17 -Wall -Wextra -Wconversion -Werror`（Makefile 默认额外加 `-O2 -Iinclude`）。

## 命令行审批器

```sh
./build/btrfs-approve <image> [<image>...]          # 人类可读报告
./build/btrfs-approve --json <image>                # 机器可读 JSON
```

退出码：`0` 全部镜像通过；`1` 至少一个镜像被拒绝；`2` 用法或 I/O 错误。
示例（合规镜像）：

```
Verdict: ACCEPTED
image_bytes=4194304 csum_type=0 nodesize=4096 sectorsize=4096
chunks(sys_entries=1,tree_items=2,map_entries=2) nodes=4 (leaf=3,internal=1) ...
All Btrfs safety checks passed.
```

拒绝时列出稳定错误码，例如 `[TREE_CYCLE]`、`[LEAF_ITEM_OVERLAP]`、
`[CHUNK_PHYSICAL_OOB]`、`[SB_CSUM_MISMATCH]`。

可用 `./build/btrfs-fixture <kind> <out.img>` 生成演练镜像，`kind` 包括：
`compliant-crc`、`compliant-sha`、`cycle`、`shared`、`leaf-overlap`、
`leaf-header`、`leaf-oob`、`chunk-phys-oob`、`chunk-overflow`、
`chunk-overlap`。

## 库 API

```cpp
#include <btrfs_guard/btrfs_guard.hpp>

// 内存镜像（缓冲在调用期间保持有效）
btrfs_guard::Report report = btrfs_guard::verifyBuffer(data, size);

// 或直接校验文件（I/O 失败抛 std::runtime_error；恶意镜像返回 rejected Report）
report = btrfs_guard::verifyFile("/path/to/image.img");

if (report.accepted) { /* 允许挂载 */ }
else {
    for (const auto& f : report.findings)
        std::cerr << f.toText() << '\n';   // [CODE] (stage) message @offset
    std::string json = report.renderJson("/path/to/image.img");
}

// 审批器便捷封装：
std::string reason;
bool safe = btrfs_guard::approveFile(path, &reason);
```

C 嵌入接口见 `include/btrfs_guard/c_api.h`
（`btrfs_guard_verify_file` / `btrfs_guard_report_free`）。

## 测试覆盖

`tests/test_btrfs_guard.cpp` 共 23 个测试组，使用内置高保真镜像构造器
（正确布局 Superblock、sys_chunk_array、Chunk Tree、Root B-Tree，
并按所选算法重算全部校验和）覆盖任务要求的全部场景：

- 合规 CRC32C 镜像完整校验（断言遍历节点/条目统计）与合规 SHA-256 镜像；
- Superblock CRC32C / SHA-256 篡改（翻转保留字节后 `SB_CSUM_MISMATCH`）；
- 魔数错误、nodesize/sectorsize 非法（非 2 次幂/越界）、
  `sys_chunk_array_size>2048`、不支持的 csum 类型、镜像截断；
- 节点 csum 篡改、`bytenr` 自指不一致、`level>=8`、`nritems` 超容量；
- 叶子 `btrfs_item` 数据区重叠、侵入 item 头数组、越出节点；
- B-Tree 父子环路与共享子块；
- Chunk 物理映射越界（sys array 与 Chunk Tree 两处）、逻辑区间重叠、
  `logical+length` u64 溢出；
- CRC32C/SHA-256 标准向量（`123456789` → `0xE3069283` 等）、
  `ChunkMap` 单元测试、文件 API 与 C ABI。

此外对解析器运行过 ASan+UBSan 的 19,000 组随机/变异/截断输入 fuzz，
未发现内存安全或未定义行为问题。

## 格式支持与边界

- 面向**单个原始 Btrfs 镜像字节流**（单设备视角）；stripe 的 `devid` 不参与
  多设备路由，所有 stripe 物理范围均按本镜像字节数做边界证明。
- 映射精确支持 SINGLE（单 stripe 线性）、DUP/RAID1（多 stripe 全副本，取
  主副本读取）与 RAID0（64KiB stripe 交错公式）；RAID10/5/6 等几何在映射
  阶段按保守上界校验物理范围，若树节点恰好落在无法安全推导的几何中则
  fail-closed（`TREE_UNSUPPORTED_MAPPING`）。
- 只校验挂载决策所需的元数据树（Chunk Tree 与 Root Tree 及其全部可达节点），
  不解析文件数据区；库本身只读镜像、不修改任何字节。

## 需求对照

| 任务要求 | 实现位置 | 测试 |
| --- | --- | --- |
| Superblock 偏移/魔数/csum_type/尺寸/数组约束 + 校验和常量时间比对 | `src/verifier.cpp` | `testSuperblock*`、`testCompliant*` |
| 内置 CRC32C 与 SHA-256，严格标志零警告编译 | `src/checksums.cpp`、`Makefile`、`CMakeLists.txt` | `testChecksumVectors` |
| Chunk 解析与安全映射表、重叠/溢出/物理越界拦截 | `src/chunk_map.cpp`、`src/verifier.cpp` | `testChunk*` |
| 节点头五项校验 + 叶子 item 区间三类越界 | `src/tree_walker.cpp` | `testNode*`、`testLeafItem*` |
| 环路与共享子块检测 | `src/tree_walker.cpp` | `testTreeCycle`、`testTreeSharedChild` |
| 可嵌入库 + 挂载审批 CLI + 单元测试 | `include/`、`src/`、`tools/`、`tests/` | `make test` / `ctest` |
