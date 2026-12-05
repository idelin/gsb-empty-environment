# NILFS2 静态安全审计库

这是一个面向云主机镜像准入流程的 C++17、零第三方依赖、可嵌入静态库。它直接读取 Linux
NILFS2 镜像的主/备超级块、活跃部分段摘要与元文件块引用，在不调用内核挂载逻辑的情况下
检查会导致除零、越界、死循环或块归属混淆的磁盘结构。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

默认启用 `-Wall -Wextra -Wpedantic -Werror`。项目通过 `add_subdirectory` 暴露
`nilfs2_audit` CMake target，可直接嵌入宿主程序。

```cmake
add_subdirectory(path/to/nilfs2-audit)
target_link_libraries(image_gate PRIVATE nilfs2_audit)
```

## 公共接口

```cpp
#include "nilfs2_audit/audit.hpp"

std::vector<std::uint8_t> image = ...;
nilfs2_audit::Options options;
auto report = nilfs2_audit::audit(image, options);

if (!report.valid()) {
  for (const auto& diagnostic : report.diagnostics) {
    // diagnostic.code / severity / offset / block / message
  }
}
```

可使用 `audit(const void*, std::size_t, const Options&)` 直接审计内存映射或宿主缓存。
`audit_file(path, options)` 提供便利的整文件读取入口。`detect_block_overlaps(claims)`
可单独复用于宿主已有的块归属表。

主要报告字段：

- `primary`、`secondary`：两份超级块的核心几何参数与 CRC 校验结果。
- `segments`：从 `s_last_pseg` 开始的活跃部分段链。
- `claims`、`block_conflicts`：汇总后的物理块声明及冲突组。
- `btree_nodes`、`metadata_files`：DAT/CPFILE/SUFILE/IFILE 中识别出的 B-Tree 节点与块统计。
- `diagnostics`：带稳定错误码、严重级别、物理偏移和块号的结构化发现。

## 检查项

1. 超级块：魔数 `0x3434`、`s_log_block_size`、`s_blocks_per_segment`、`s_nsegments`、
   `s_first_data_block`、`s_last_cno`、`s_last_pseg`、CRC32、64 位乘法溢出、镜像容量和
   主备几何冲突。块大小限定在 `[1024, 65536]`。
2. 段链：从主超级块的 `s_last_pseg` 开始解析 `nilfs_segment_summary`，校验摘要 CRC、块号、
   摘要字节和 `nilfs_finfo`/`nilfs_binfo` 边界；同时记录已访问块与段号，检测自环和闭合环
   （`ss_next` 为 0 或 `UINT64_MAX` 时终止）。
3. B-Tree：识别元文件块中的 `nilfs_btree_node`，校验层级上限、节点容量、子指针物理范围、
   节点内键严格递增、层级一致性、共享节点和父子重入环路。
4. 块归属：汇总主备超级块、段摘要块、DAT/CPFILE/SUFILE/IFILE 以及活跃部分段的负载块，
   对同一物理块的不同 owner、不同虚拟块号或摘要/负载重叠发出 `block_overlap`。

## 离线审计语义

- 备超级块位置与内核一致：镜像末尾最后一个 4096 字节对齐块，即
  `((image_size / 4096) - 1) * 4096`。
- 超级块 CRC 使用 `s_crc_seed` 作为初始值，跳过 `s_sum` 字段；段摘要 CRC 从摘要头偏移
  `8` 开始覆盖 `ss_sumbytes - 8` 字节，与 NILFS2 的 `ss_sumsum` 计算方式一致。
- B-Tree 子指针先按当前活跃段建立的虚拟块到物理块映射解析；未命中时会按可配置的
  `allow_absolute_btree_pointers` 将合法范围内的值作为物理块解释，便于静态夹具和宿主
  自定义解析器复用。
- 这是离线结构审计库，不是完整 fsck。若 B-Tree 子节点只存在于未被活跃段链覆盖的旧
  检查点，宿主应先提供包含对应 DAT 映射的镜像视图，否则审计器会保守地报告指针越界。
- `max_summary_bytes`、`max_segment_chain`、`max_btree_nodes` 和 `max_btree_level`
  用于限制恶意输入造成的解析工作量。

## 测试覆盖

`nilfs2_audit_tests` 为自包含测试，不依赖测试框架，当前覆盖：

- 合法主备超级块、段摘要和 CRC 布局。
- 超级块 `s_nsegments * s_blocks_per_segment` 64 位溢出与物理容量超限。
- 非法块大小和主备几何冲突。
- 段链闭合环路与段摘要 CRC 损坏。
- B-Tree 键值乱序、节点自环、层级上限与子指针越界。
- DAT/CPFILE 元数据块重叠，以及活跃段摘要/负载块重叠。
