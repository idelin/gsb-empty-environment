不可变根文件系统镜像发布门禁与只读块设备完整性组件需要一套可嵌入存储驱动及发布管线的 C++17 核验库，用于对 Linux dm-verity v1 镜像的 Superblock、Merkle 哈希树与数据块执行根摘要一致性与越界篡改核验。仅提供头文件与库接口，零第三方依赖，在 -std=c++17 -Wall -Wextra -Wconversion -Werror 下零告警编译。核心要求：1）按小端序解析 512-byte dm-verity v1 Superblock（8 字节魔数 "verity\0\0"、version==1、hash_type==1、uuid、algorithm 支持 "sha256"/"sha512"、data_block_size 与 hash_block_size 须为 512..65536 的 2 的幂、data_blocks、salt_size<=256 及 salt 字节，校验保留区全零），依据 data_blocks、块尺寸与摘要字节长精确计算每哈希块摘要容量 hashes_per_block = hash_block_size / digest_size、Merkle 树总层数与标准 dm-verity 磁盘布局中每层的精确起始块偏移（根块位于哈希区起始块，向下逐层连续排列至数据块之上的叶哈希层），校验总尺寸计算无 64 位整数溢出；2）零依赖自实现符合 FIPS 180-4 的 SHA-256 与 SHA-512，按 dm-verity v1（hash_type==1）规范对每个数据块与内部哈希块计算加盐摘要 Hash(salt || block_bytes)（不足 hash_block_size 尾部补零），实现整盘镜像自底向上全量校验至预期 Root Digest，以及基于块号的单数据块 Merkle 审计路径（Inclusion Proof）快速核验；3）检出五类完整性破坏与构造攻击：数据块或内部哈希块任意比特篡改致根摘要失配、哈希块尾部超出有效摘要槽位的填充区存在非零隐写字节、salt_size 越界或盐值与预期根摘要绑定不符、block_idx >= data_blocks 越界索引或 64 位偏移溢出、以及数据区与哈希树区物理偏移重叠构造的自引用碰撞。提供自包含单元测试，覆盖完整 dm-verity v1 镜像构建与全量/单块路径核验通过、数据块与中间哈希节点篡改拦截、尾部非零填充隐写检出、超界块索引与 64 位溢出阻断及数据区与哈希区重叠拒绝场景。

---

## 交付物

纯头文件、零第三方依赖的 C++17 库，所有函数 `noexcept`，核验热路径不做动态内存分配。

- `include/dmverity/sha2.hpp`：FIPS 180-4 的流式/一次性 `Sha256`、`Sha512` 实现。
- `include/dmverity/verity.hpp`：公共接口（Superblock 解析、Merkle 布局、全量/单块/审计路径核验、`BlockReader` 抽象）。
- `include/dmverity/verity_impl.hpp`：上述接口的内联实现（由 `verity.hpp` 自动包含）。
- `include/dmverity/builder.hpp`：可选的镜像构建器，供发布管线与测试生成规范 v1 镜像。
- `tests/test_dmverity.cpp`：自包含单元测试（无第三方测试框架）。

## 磁盘布局与布局计算

`computeTreeLayout` 严格按小端序解析 512 字节 Superblock，校验魔数、`version==1`、
`hash_type==1`、算法名（`sha256`/`sha512`）、块尺寸（512..65536 的 2 的幂）、
`data_blocks>0`、`salt_size<=256` 以及 `pad`/`pad2`/尾部保留区全零。

Merkle 布局参数：

- `hashes_per_block = hash_block_size / digest_size`（SHA-256 为 128@4096，SHA-512 为 64@4096）。
- 层级自叶向根收敛：每层块数 `ceil(上层摘要数 / hashes_per_block)`，直到根层恰为 1 块。
- 根块位于哈希区起始块（`start_block=0`），各下层在其后连续排列，叶层紧贴数据区。
- 所有块数、字节偏移与总尺寸均经 `__builtin_add_overflow`/`__builtin_mul_overflow`
  溢出检查，溢出统一返回 `Status::Overflow`。

加盐摘要遵循 hash type 1：`digest = Hash(salt || block_bytes)`，数据块不足
`hash_block_size` 时尾部补零；内部哈希块按完整 `hash_block_size` 计算。根摘要即
`Hash(salt || root_block)`。

## 公共 API

```cpp
#include "dmverity/verity.hpp"
#include "dmverity/builder.hpp"

dmverity::SuperblockInfo sb;
dmverity::Status s = dmverity::parseSuperblock(raw_512_bytes, sb);

dmverity::TreeLayout layout;
s = dmverity::computeTreeLayout(sb, layout);
s = dmverity::validateExtents(layout_extent_data, layout_extent_hash);

dmverity::MemoryBlockReader reader(image.data(), image.size()); // 或自定义 BlockReader
dmverity::VerifyOptions opt;
opt.expected_root = root_digest.data();
opt.expected_root_size = root_digest.size();

s = dmverity::verifyImage(reader, sb, layout, extents, opt);       // 整盘自底向上
s = dmverity::verifyDataBlock(reader, sb, layout, extents, idx, opt); // 单块快速核验

dmverity::MerkleProof proof;
dmverity::buildInclusionPath(layout, idx, proof);                  // 构造审计路径
dmverity::verifyInclusionPath(reader, sb, layout, extents, proof, opt);
```

`BlockReader` 为纯虚接口，可由内存镜像、io_uring 存储驱动或网络拉取管线实现，
库本身不绑定具体 I/O。

## 五类破坏/攻击与对应状态码

| 攻击类别 | 返回状态 |
| --- | --- |
| 数据块或内部哈希块比特篡改致根失配 | `DataBlockMismatch` / `HashBlockMismatch` / `RootDigestMismatch` |
| 哈希块尾部有效槽位之外的非零隐写填充 | `NonZeroPadding`（全量核验先做整树填充审计） |
| `salt_size` 越界或盐值与根摘要绑定不符 | `SaltSizeOutOfRange` / `SaltMismatch` |
| `block_idx >= data_blocks` 越界或 64 位偏移溢出 | `BlockIndexOutOfRange` / `Overflow` |
| 数据区与哈希树区物理偏移重叠（自引用碰撞） | `RegionOverlap` |

## 构建与测试

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

测试可执行文件以 `-std=c++17 -Wall -Wextra -Wconversion -Werror -pedantic` 编译。
直接调用编译器时：

```sh
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude \
    tests/test_dmverity.cpp -o dmverity_tests && ./dmverity_tests
```

测试覆盖：完整镜像构建与全量/单块/审计路径通过、SHA-256/SHA-512 FIPS 已知答案、
数据块与中间节点篡改拦截、叶层与根层非零填充隐写检出、盐绑定不符、超界索引与
64 位溢出阻断、数据/哈希区重叠拒绝，以及畸形 Superblock 各字段拦截。
