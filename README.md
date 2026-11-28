# Btrfs Image Audit

一个可嵌入的 C++17 静态库，用于在挂载不可信 Btrfs 镜像前执行离线结构与完整性审计。实现不依赖 Linux 内核头文件或任何第三方库，并显式按小端格式读取磁盘字段。

## 审计内容

- 校验 64 KiB 处超级块魔数、CRC32C、`sectorsize`、`nodesize`、`total_bytes` 与 `sys_chunk_array_size`。
- 严格顺序解析 `sys_chunk_array` 中的 `(btrfs_disk_key, btrfs_chunk)`，检查 Chunk 键、Stripe 数量、`stripe_len`、物理区间溢出及镜像边界。
- 通过 `sys_chunk_array` 定位并递归加载 Chunk Tree，补全全部 `CHUNK_ITEM`。
- 对完整 Chunk 表检查逻辑区间重叠、不同 Chunk 的物理 Stripe 重叠，以及物理 Stripe 覆盖 `[0x10000, 0x11000)` 超级块保留区。
- 递归校验 `chunk_root` 与 `root` B-Tree：节点 CRC32C、`fsid`、`bytenr`、层级递减、Key 严格递增、指针环路。
- 校验叶节点 Item 数据区边界、与项头数组的隔离、Item 间数据重叠。
- 提供逻辑地址到物理地址翻译；支持 SINGLE、DUP/RAID1 镜像读取及 RAID0/RAID10 条带映射。
- 对无法安全复现内核条带映射的 RAID5/RAID6 配置 fail-closed，避免审计视图与内核视图不一致。

任何结构异常都会返回 `AuditResult::ok == false`，并在 `AuditResult::error` 中给出稳定错误码、相关偏移和诊断消息。审计过程只读取镜像，不执行挂载或文件系统代码。

## 构建与测试

```sh
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

库目标和测试目标均使用 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译。

## 接口

```cpp
#include "btrfs_audit.h"

std::vector<std::uint8_t> image = load_image();
btrfs_audit::AuditResult result =
    btrfs_audit::audit_image(image.data(), image.size());

if (!result.ok) {
    // result.error.code / result.error.offset / result.error.message
}

std::uint64_t physical = 0;
if (result.chunk_table.translate(logical_address, physical)) {
    // physical 为本次校验通过的 Chunk 映射结果
}
```

`crc32c()` 同时作为公开辅助函数提供，使用 Castagnoli 多项式 `0x82F63B78`，返回标准 CRC32C 值。

## 测试覆盖

测试程序在内存中构造完整镜像，包括 64 KiB 超级块、`sys_chunk_array`、Chunk Tree、两级 Root Tree 和叶项，并覆盖：

- 合法镜像、Chunk Tree/Root Tree 遍历及逻辑-物理翻译。
- CRC32C 标准向量与超级块、B-Tree 节点 CRC 篡改。
- 逻辑 Chunk 重叠、物理 Stripe 覆盖超级块、跨 Chunk 物理重叠。
- B-Tree 指针环路、未映射逻辑地址、节点身份篡改。
- Key 乱序、叶项数据重叠与越界。
- `sys_chunk_array` 尺寸上限。
