macOS 磁盘镜像取证与终端准入网关在挂载不可信 APFS（Apple File System）容器镜像前，需要离线解析原始块流中的容器超级块（`NXSB`）、对象映射表（OMAP）B-Tree 与卷超级块（`APSB`），阻断攻击者利用伪造 Fletcher-64 块校验和、B-Tree 节点环路、越界物理块号或跨卷扩展区交叉重叠触发内核驱动越界读写与信息泄漏。请在当前仓库中实现一个可嵌入的 C++17 静态库（仅提供头文件与库接口，零第三方依赖，自行实现 APFS Fletcher-64 校验和算法，`-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译）：

1. **32 字节 APFS 对象头（`obj_phys_t`）与 Fletcher-64 校验和严格验证**：实现规范 APFS Fletcher-64 算法（将块内前 8 字节校验和置零后按 32 位小端字分块累加 `sum1`/`sum2` mod `0xFFFFFFFF` 并推导最终 64 位校验和），校验 `NXSB` 容器超级块魔数（`NXSB`）、块大小（4096 字节的 2 的幂次且 <= 65536）、总块数不超出镜像大小、交易号 `xid` 单调一致及检查点描述符区边界。
2. **OMAP 对象映射表与 APFS B-Tree 节点内部布局防越界/环路审计**：解析容器与卷的 OMAP 头（`om_tree_oid`）并递归遍历 B-Tree 节点（`btree_node_phys_t`：`btn_flags` 区分根/叶/固定长、`btn_level` 逐层递减至 0、`btn_nkeys`、`btn_table_space`/`btn_free_space`/`btn_key_free_list`/`btn_val_free_list`），精确核验 TOC 索引表（`kvloc_t`/`kvoff_t`）中每条 Key/Value 相对偏移（Key 从键区首部正偏移、Value 从块尾或 `btree_info_t` 之前负偏移）互不重叠、不越出块边界；使用已访问 `oid`/物理块号集合阻断 B-Tree 指针环路，并校验同节点内 `(oid, xid)` 键严格升序。
3. **多卷 `APSB` 与文件扩展区（`J_OBJ_FILE_EXTENT`）跨卷重叠及隔离违例检测**：解析容器内引用的全部卷超级块（魔数 `APSB`、`fs_index`、`root_tree_oid`、`omap_oid`），沿卷文件目录 B-Tree 提取所有文件物理扩展区 `[phys_block_num, phys_block_num + block_count)`；严格检测：(a) 任意扩展区超出容器总块数或发生 64 位回绕；(b) 两个不同卷（`APSB`）引用了重叠的物理块区间（跨卷信息泄漏/写污染）；(c) 任意数据扩展区回指覆盖 `NXSB`、检查点或 B-Tree 元数据块。

交付头文件、源码、构建配置与单元测试，覆盖合法最小 APFS 容器+OMAP+APSB 构造与全量验证、Fletcher-64 单字节篡改检测、B-Tree 键/值区重叠与节点环路阻断、跨卷扩展区交叉重叠及元数据块覆写等攻防场景。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

静态库目标为 `apfs_audit`，公共接口位于 `include/apfs_audit/apfs_audit.h`。所有目标均使用 C++17，并启用 `-Wall -Wextra -Wconversion -Werror`，无第三方运行时依赖。

## 公共接口

- `fletcher64(block, block_size)`：按 APFS 规范计算 Fletcher-64，计算时将前 8 字节校验和字段视为零。
- `verifyChecksum(block, block_size)`：验证块内保存的 Fletcher-64 校验和。
- `auditImage(image)` / `auditImage(image, size)`：审计完整原始镜像，返回类型化错误、卷信息、扩展区和受保护元数据块。

## 已覆盖的防护

- NXSB 魔数、4096–65536 的 2 次幂块大小、镜像容量、检查点边界、对象头和校验和。
- 容器与卷 OMAP 的固定长 B-Tree、TOC 边界、键/值偏移、记录重叠、`(oid,xid)` 严格升序、层级递减和 OID/物理块环路。
- 多卷 APSB 发现、卷 OMAP 与文件树解析。
- `J_OBJ_FILE_EXTENT` 的 64 位回绕、容器越界、跨卷物理块重叠，以及对 NXSB、检查点、OMAP 和 B-Tree 元数据块的覆写检测。

单元测试在内存中构造最小多卷 APFS 镜像，并覆盖合法镜像、单字节篡改、B-Tree 偏移破坏、节点环路、扩展区越界/回绕、跨卷重叠和元数据覆写场景。
