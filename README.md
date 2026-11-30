# ext4 Safety Audit

可嵌入的 C++17 静态库，用于在挂载不可信 ext4 镜像前执行只读安全准入审计。
实现不依赖任何第三方库，CRC32C 为内置 Castagnoli 反射实现。

## 能力

- 解析偏移 `1024` 处的 1024 字节小端 `ext4_super_block`，核验魔数、块大小、
  每组块数/Inode 数、64 位块计数和组描述符大小。
- 在 `METADATA_CSUM` 模式下核验超级块 CRC32C，并以
  `crc32c(~0U, s_uuid, 16)` 生成后续元数据校验种子。
- 审计 64 位 `ext4_group_desc`、字段高位组合、Linux 内核规范的组描述符
  CRC32C（`bg_checksum` 字段按零参与计算）及块位图 CRC32C。
- 将每个块组的超级块、GDT、块位图、Inode 位图和 Inode 表视为物理区间，
  检测越界和跨组/组内重叠。
- 审计 MMP 块物理位置、魔术、序列号状态、检查间隔、节点/设备名及 CRC32C。
  冷镜像策略下只接受 `EXT4_MMP_SEQ_CLEAN`。
- 对每个块位图统计有效位中的零位数量，分别与 `bg_free_blocks_count` 和
  超级块 `free_blocks_total` 对账。

所有发现项都通过 `AuditReport::findings` 返回；`safe_to_mount()` 仅在没有任何
发现项时返回 `true`。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

库与测试均使用 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 构建。

## 接口

```cpp
#include "ext4_audit.hpp"

#include <cstdint>
#include <vector>

std::vector<std::uint8_t> image;
// Load the raw image bytes into image.
const ext4_audit::AuditReport report =
    ext4_audit::audit_ext4_image(image);

if (!report.safe_to_mount()) {
  for (const ext4_audit::AuditFinding& finding : report.findings) {
    // finding.code, finding.group_index, finding.block, finding.detail
  }
}
```

也可以直接传入 `data + size`：

```cpp
ext4_audit::AuditReport report =
    ext4_audit::audit_ext4_image(bytes.data(), bytes.size());
```

`crc32c()` 暴露 ext4 风格的无最终异或 CRC32C 状态计算，可直接用于独立复核：

```cpp
const std::uint32_t checksum =
    ext4_audit::crc32c(0xFFFFFFFFU, data, length);
```

## 错误码

主要拦截码包括：

- `SUPERBLOCK_CSUM_MISMATCH`
- `GDT_CSUM_MISMATCH`
- `GROUP_METADATA_OVERLAP`
- `GROUP_METADATA_OUT_OF_RANGE`
- `UNSUPPORTED_LAYOUT`
- `MMP_BLOCK_OUT_OF_RANGE`
- `MMP_BLOCK_OVERLAP`
- `MMP_SEQ_INVALID`
- `MMP_ACTIVE_OR_DIRTY_MOUNT`
- `MMP_CSUM_MISMATCH`
- `BITMAP_CSUM_MISMATCH`
- `FREE_BLOCK_COUNT_INCONSISTENT`

`error_code_name()` 返回稳定的诊断名称。审计器会继续收集发现项，而不是仅返回
第一个错误；只有无法安全继续解析的结构性错误才提前结束。

## 测试覆盖

`tests/ext4_audit_tests.cpp` 内含自包含的合成 ext4 镜像生成器，覆盖：

- 合法 64 位 `METADATA_CSUM` + 洁净 MMP + 多块组镜像；
- 合法 32 位描述符/低 16 位位图校验和镜像；
- 超级块、GDT、MMP 和块位图单字节篡改；
- MMP 指向块组块位图、活跃/fsck/非法序列号、控制字符名称；
- 两个块组共享 Inode 表或块位图；
- 块位图实测空闲数与 GDT/超级块声明不一致。

## 适用范围

审计对象为内存中的完整原始镜像。当前实现针对经典线性 GDT 布局；`meta_bg`
分布式组描述符表和 bigalloc 集群语义不在本库的审计范围内。MMP 检查间隔采用
内核安全范围 `[3, 300]` 秒。
