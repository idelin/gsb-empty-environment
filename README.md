macOS 镜像取证与虚拟磁盘安全网关在接入不可信 APFS（Apple File System）原始容器镜像前，需要对其容器超级块（`NXSB`）、对象映射表（Omap）B-Tree、卷超级块（`APSB`）及快照元数据树执行静态完整性与防环路审计，阻断恶意镜像通过篡改 Fletcher-64 块校验和、构造 Omap B-Tree 物理块环路或虚拟 OID 自引用死循环、伪造加密卷保护标志降级、或将快照元数据指向越界块/回滚 `xid` 来诱发内核解析器越界读。请在当前仓库中实现一个可嵌入的 C++17 静态库（仅提供头文件与库接口，零第三方依赖，自行实现 APFS Fletcher-64 校验和，`-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译）：

1. **对象通用头（32 字节 `obj_phys_t`）Fletcher-64 与 `NXSB` 容器超级块核验**：对镜像中访问的每个物理块严格校验 `obj_phys_t.o_cksum`（按 APFS 规范对 `[8, block_size)` 计算 64 位 Fletcher-64 校验和，拒绝任何比特篡改）；校验容器超级块魔数 `0x4253584E`（`"NXSB"`）、`nx_block_size`（4096–65536 的 2 的幂次）、`nx_block_count * nx_block_size <= image_size`（无 64 位溢出）、`nx_next_xid > o_xid`、检查点描述符区与数据区（`nx_xp_desc_base/blocks`、`nx_xp_data_base/blocks`）边界合法且不互相重叠。
2. **Omap 对象映射与 `btree_node_phys_t` 环路及 TOC 越界阻断**：从 `nx_omap_oid` 解析容器 Omap 并递归遍历 `btree_node_phys_t`（56 字节节点头 + 根节点尾部 40 字节 `btree_info_t`），逐层校验 `btn_level` 严格递减至 0、TOC 表空间（`btn_table_space`）与键值数据区完全落于节点有效载荷内且互不重叠、键 `(oid, xid)` 严格有序；维护活跃物理块地址栈与深度上限，阻断节点指针回指祖先物理块构成的 B-Tree 环路、物理地址 `paddr >= nx_block_count` 越界，以及指向检查点保护区的非法映射。
3. **卷超级块（`APSB`）加密状态与快照元数据树越界审计**：通过容器 Omap 解析 `nx_fs_oid` 列表中的卷超级块（魔数 `0x42535041` `"APSB"`），核验 `apfs_fs_flags` 与 `apfs_wrapped_meta_crypto_state` 一致性（拒绝声明加密卷却将 `APFS_FS_UNENCRYPTED` 置位或密钥保护类非法的降级篡改）；遍历卷 `apfs_snap_meta_tree_oid` 对应的快照元数据树，校验每条快照记录的 `extentref_tree_oid`、`sblock_oid` 均可通过 Omap 解析至合法物理块，且快照事务号 `xid <= nx_next_xid`，拦截越界快照引用与 `xid` 越权篡改。

交付头文件、源码、构建配置与单元测试，覆盖合法 APFS 容器（`NXSB` + Omap B-Tree + `APSB` + 快照元数据树）全量校验、Fletcher-64 校验和篡改、Omap B-Tree 物理块环路与 TOC/键值区重叠、`APSB` 加密标志冲突以及快照 `sblock_oid` 越界与 `xid` 异常等攻防场景。

## 实现

- `include/apfs_audit/apfs_audit.h`：稳定的 C++17 公共接口、错误码、审计限额与报告结构。
- `src/apfs_audit.cpp`：不依赖第三方库的 APFS 元数据解析与校验实现。
- `tests/apfs_audit_tests.cpp`：自包含的 APFS 镜像构造器与攻防测试用例。
- `CMakeLists.txt`：静态库、安装规则与 CTest 集成。

解析器全程使用显式小端读取和整数边界检查，不把磁盘结构直接映射到 C++ 结构体。所有实际访问的元数据块都会重新计算并比对 Fletcher-64；所有 `base + count`、`offset + length`、`paddr * block_size` 计算均在 64 位溢出前完成边界判定。B-Tree 遍历同时维护活跃物理块栈、物理块访问集合、严格层级递减检查和深度上限。

容器 Omap 的启动解析采用受限扫描：在 `nx_block_count` 范围内寻找唯一一个 `o_oid == nx_omap_oid` 且校验和有效的 `OBJECT_TYPE_OMAP` 对象。物理 B-Tree 使用 `OBJECT_TYPE_PHYSICAL`/`BTREE_PHYSICAL` 地址；虚拟 B-Tree 子节点必须通过已建好的容器 Omap 解析。该策略不依赖宿主文件系统或 Apple 私有库。

## 构建

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

静态库目标为 `apfs_audit`（别名 `apfs_audit::apfs_audit`）。库目标与测试目标均启用 `-std=c++17 -Wall -Wextra -Wconversion -Werror`（非 MSVC 编译器）。

## 接口

```cpp
#include "apfs_audit/apfs_audit.h"

apfs_audit::Limits limits;
limits.max_btree_depth = 32;

apfs_audit::Report report =
    apfs_audit::audit_apfs_image(image_bytes, image_size, limits);

if (!report.ok()) {
    for (const apfs_audit::Issue& issue : report.issues) {
        // issue.code, issue.block, issue.oid, issue.detail
    }
}
```

`Report` 还会返回已核验物理块数、Omap 映射数、B-Tree 节点数、卷数、快照数及快照引用数，便于网关记录审计证据。`audit_apfs_image` 不修改输入缓冲区，不发起 I/O，也不执行任何解密操作。

## 测试覆盖

- 合法合成容器：`NXSB`、两级 Omap B-Tree、`APSB`、虚拟快照元数据树及有效快照引用。
- `NXSB` 与 Omap 对象的 Fletcher-64 比特篡改。
- `nx_block_count` 越界、`xid` 顺序错误、检查点区域重叠。
- Omap B-Tree 子节点回指祖先物理块、层级跳跃、物理地址越界。
- TOC 表空间、键区和值区相互重叠。
- Omap `(oid, xid)` 键序被破坏。
- Omap 映射指向检查点数据保护区。
- `APFS_FS_UNENCRYPTED` 与包装密钥状态冲突、缺少加密模式、非法密钥保护类。
- 快照 `sblock_oid` 越界/无映射、快照 `xid > nx_next_xid`。
