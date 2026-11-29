# ext4 HTree 静态安全审计库

面向 Linux 容器磁盘取证和安全准入场景的 C++17 静态库。它不依赖
`libext2fs`、OpenSSL 或其他第三方库，可对不可信 ext4 HTree 目录的
逻辑块流执行只读结构审计。

## 审计能力

- 校验 `dx_root` 伪 `.`/`..`、`dx_root_info`、`dx_countlimit` 和
  `dx_node` 伪空 dirent 头。
- 递归遍历 `indirect_levels <= 2` 的 HTree；阻断祖先块环路、DAG 子块
  别名、越界块和未被引用的孤儿块。
- 校验每层 `dx_entry` 哈希键非递减，并将最低位 `1` 作为哈希碰撞延续
  标志归一到同一哈希组。
- 使用调用方提供的 `s_hash_seed[4]` 实现 Linux `DX_HASH_TEA` 主/次
  哈希，执行 `hash & ~1U` 规范化，并核验叶块路由区间。
- 校验 `ext4_dir_entry_tail` 与 `dx_tail` 结构，并重算 ext4 约定的
  Castagnoli CRC32C。
- 逐条切片 `ext4_dir_entry_2`，检查 `rec_len`、活跃条目 `file_type`、
  文件名以及 Slack Space 中的隐藏载荷或伪造目录项。
- 检出同叶块或跨叶块的重复活跃文件名。

所有问题进入 `AuditReport::diagnostics`，并附带逻辑块号与块内偏移。
隐藏 Slack 载荷使用固定诊断码 `REC_LEN_HIDDEN_PAYLOAD`。

## 构建

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

库目标使用 C++17，并以 `-Wall -Wextra -Wconversion -Werror` 编译。
也可通过 `add_subdirectory()` 将本仓库嵌入现有 CMake 工程：

```cmake
add_subdirectory(ext4-htree-audit)
target_link_libraries(your_target PRIVATE ext4_htree_audit)
```

## 使用

```cpp
#include <ext4_htree_audit/ext4_htree_audit.hpp>

using namespace ext4_htree_audit;

DirectoryImage image;
image.block_size = 4096;
image.blocks = std::move(directory_logical_blocks);

DirectoryMetadata metadata;
metadata.uuid = fs_uuid;             // 16 bytes
metadata.dir_ino = directory_inode;
metadata.dir_gen = directory_generation;
metadata.hash_seed = htree_seed;      // s_hash_seed[4]
metadata.has_metadata_csum = true;

AuditOptions options;
options.max_slack_payload_bytes = 0;  // 默认：任意非零 Slack 都会上报

const AuditReport report =
    audit_directory(image, metadata, options);

if (!report.ok()) {
    for (const Diagnostic& diagnostic : report.diagnostics) {
        // diagnostic.code / block_index / offset / detail
    }
}
```

连续镜像也可直接传给 `audit_directory(data, size, block_size, ...)`；
`size` 必须是 `block_size` 的整数倍。

## ext4 兼容语义

- 逻辑块 `0` 必须是 `dx_root`；块大小支持 1024 到 65536 的 2 的幂次。
- 索引块和叶块均按携带尾部结构的 HTree 块审计。叶块尾部固定为
  12 字节；索引块尾部固定为 8 字节。
- ext4 元数据校验和种子为
  `crc32c_ext4(crc32c_ext4(~0, uuid), dir_ino) + dir_gen`，
  采用 CRC32C 反射多项式 `0x82f63b78`，不执行最终 XOR。
- 叶块 CRC 覆盖尾部之前的整个目录数据区。HTREE 索引 CRC 覆盖头部与
  `count` 个在用槽位，再覆盖 `dx_tail` 的保留字段和置零的校验和字段。
- 根索引按主哈希路由。更深层节点同时兼容主哈希键和 Linux ext4 实际
  使用的 minor-hash 键，避免误报合法双层目录。
- 碰撞延续叶块按同一规范化哈希组计算上界，使同组多个叶块都能通过
  `[hash_min, hash_max)` 检查。

## 测试覆盖

`tests/audit_tests.cpp` 包含：

- 标准 CRC32C 与 TEA 已知向量，包括非 ASCII signed 输入；
- 1024 字节和 65536 字节块、合法单层/双层 HTree 与有效 CRC32C；
- 真实 TEA 碰撞名对形成的碰撞延续叶块；
- `dx_node` 祖先环路、哈希键乱序、DAG 别名和孤儿块；
- 叶块 CRC 篡改、索引 CRC 篡改、非法 `rec_len`；
- Slack Space 伪造 dirent、策略阈值、非法文件类型和文件名；
- 哈希落入错误叶块，以及跨叶块重复文件名。
