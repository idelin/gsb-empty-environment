# LMDB 镜像审计模型与违规码参考

`lmdb_audit` 在只读映射外来 `data.mdb` 之前，对镜像做纯解析期内存安全审计。
库只依赖 C++17 标准库，所有多字节整数按小端显式解码，所有偏移/长度访问都经过
边界检查与 64 位运算校验；畸形输入只会产生 `Finding`，不会越界读或崩溃。

## 1. 审计流程

1. 载入整个文件（`audit_file` 受 `max_file_bytes` 限制，默认 256 MiB；
   `audit_bytes` 直接借用内存）。
2. 解析双元页（物理页 0、1），按魔数与字段自洽性选择元数据方言，
   以 `mm_txnid` 较大者为活动快照（相同则取页 1）。两个元页的问题都会上报。
3. 从活动元数据的 `FREE_DBI`、`MAIN_DBI` 根页开始做有界图遍历：
   - `P_BRANCH` 页：槽位 → 分支节点 → 子页号；
   - `P_LEAF/P_LEAF2/P_SUBP` 页：槽位 → 节点；`F_BIGDATA` 进入溢出链，
     `F_SUBDATA` 解码内嵌 `MDB_db` 并递归遍历子库树；
   - `P_OVERFLOW` 页：沿溢出链遍历并做环路检测与存活页覆盖检查。
4. 交叉检查根别名、跨树共享页、溢出区覆盖存活页、树深/页数预算。
5. 输出有序的 `Finding` 列表（`code`、`severity`、`page`、`offset`、`message`），
   以及统计信息；存在 `Error` 级发现时 `passed()==false`，CLI 退出码为 1。

## 2. 磁盘布局（`lmdb09` 主配置）

模型对齐 LMDB 0.9 在 64 位小端平台上的内部结构（`mdb.c` 中的
`MDB_page`/`MDB_node`/`MDB_db`/`MDB_meta`，常量与标志值与上游一致）。

### 2.1 页 `MDB_page`（页头 16 字节，`PAGEHDRSZ == offsetof(MDB_page, mp_ptrs)`）

| 页内偏移 | 宽度 | 字段 | 说明 |
|---:|---:|---|---|
| 0 | u64 | `mp_pgno` | 页号（`pgno_t == MDB_ID == size_t`），审计会校验其与引用页号一致 |
| 8 | u16 | `mp_pad/mp_tf` | 填充/事务标志 |
| 10 | u16 | `mp_flags` | 页类型位 |
| 12 | u16 | `mp_lower` | 槽位数组结束偏移；槽数 `=(mp_lower-16)/2` |
| 14 | u16 | `mp_upper` | 节点区起始偏移（节点自页顶向下打包） |
| 16 | u16[] | `mp_ptrs` | 槽位，值为节点相对页首的字节偏移 |

页标志：`P_BRANCH=0x01`、`P_LEAF=0x02`、`P_OVERFLOW=0x04`、`P_META=0x08`、
`P_DIRTY=0x10`、`P_LEAF2=0x20`、`P_SUBP=0x40`。

`P_OVERFLOW` 页在偏移 12 的 `mp_pb` 联合字由溢出遍历器用作链/范围字
（本审计的溢出图模型以该字作为后继溢出页号，`0` 表示链结束；样本据此构造），
载荷从偏移 16 开始。

### 2.2 节点 `MDB_node`（8 字节头，`NODESIZE == offsetof(MDB_node, mn_data)`）

| 节点内偏移 | 宽度 | 字段 | 说明 |
|---:|---:|---|---|
| 0 | u16 | `mn_lo` | 叶节点：数据长度低 16 位；分支节点：子页号低 16 位 |
| 2 | u16 | `mn_hi` | 叶节点：数据长度高 16 位；分支节点：子页号中 16 位 |
| 4 | u16 | `mn_flags` | 叶节点为标志位；分支节点为子页号高 16 位（48 位页号） |
| 6 | u16 | `mn_ksize` | 键长 |
| 8 | bytes | `mn_data` | `key[mn_ksize]` 后接 value/data |

节点标志：`F_BIGDATA=0x01`、`F_SUBDATA=0x02`、`F_DUPDATA=0x04`。

- 普通叶节点：页内占用 `8 + ksize + rsize`，`rsize = mn_lo | mn_hi<<16`。
- `F_BIGDATA`：`rsize` 为逻辑值总长；内联数据区前 4 字节为溢出起始页号（u32），
  页内实际占用 `8 + ksize + 4`。
- `F_SUBDATA`：内联数据为 32 字节 `MDB_db` 记录（见 2.3）。
- 分支节点：子页号 `= mn_lo | mn_hi<<16 | mn_flags<<32`，页内占用 `8 + ksize`。

### 2.3 库描述 `MDB_db`（元数据数组与 `F_SUBDATA` 记录同构，步长 32）

| 记录内偏移 | 宽度 | 字段 |
|---:|---:|---|
| 0 | u32 | `md_pad`（`FREE_DBI` 副本中即 `mm_psize`，页尺寸） |
| 4 | u32 | `md_flags` |
| 8 | u64 | `md_depth`（树深） |
| 16 | u32 | `md_root`（根页号） |
| 24 | u64 | `md_entries` |

### 2.4 元页 `MDB_meta`（`lmdb09` 方言，记录位于元页偏移 0）

| 绝对偏移（页内） | 宽度 | 字段 |
|---:|---:|---|
| 0 | u32 | `mm_magic = 0xBEEFC0DE` |
| 4 | u32 | `mm_version`（审计不强制版本号） |
| 8 | u64 | `mm_address`（运行期映射地址，不可信，忽略） |
| 16 | u64 | `mm_mapsize` |
| 24 | `MDB_db[0]` | `FREE_DBI`：`mm_psize`@24(u32)、`md_depth`@32(u64)、`md_root`@40(u32) |
| 56 | `MDB_db[1]` | `MAIN_DBI`：`md_depth`@64(u64)、`md_root`@72(u32) |
| 88 | u64 | `mm_last_pg` |
| 96 | u64 | `mm_txnid` |
| 104 | — | 最小元记录长度 |

页尺寸 `mm_psize` 必须是 2 的幂且落在 `[256, 65536]`（LMDB 0.9 的 `indx_t` 为 u16，
页内偏移最大 65535）。超出 65536 的 2 的幂会报 `META_PAGESIZE_UNSAFE`，但仍继续
遍历以便捕获页号乘法回绕。

### 2.5 扁平 `flat64` 方言（兼容任务式/参考实现镜像）

部分合成镜像使用显式 64 位页尺寸的扁平元结构，审计器在 `lmdb09` 闸门失败而以下
字段自洽时自动采用：magic@0；`mm_txnid`@8(u64)；`mm_psize`@16(u64, 2 的幂)；
`mm_last_pg`@24(u64)；`free_root`@32(u32)；`main_root`@36(u32)；
`free_depth`@40(u64)；`main_depth`@48(u64)；最小长度 56。

## 3. 违规码与上报位置

`Finding.offset` 一律为**镜像文件内的绝对字节偏移**；对页地址类错误，
`offset` 取计算出的页基址（乘法回绕时为低 64 位结果），引用字段位置写入
`message`。

| 码 | 触发条件 | `page` | `offset` |
|---|---|---|---|
| `FILE_EMPTY` / `FILE_TOO_LARGE` / `FILE_READ_ERROR` | 载入阶段 | 0 | 0 |
| `META_BAD_MAGIC` | 元页魔数≠`0xBEEFC0DE` | 元页号 0/1 | 元页基址+0 |
| `META_BAD_PAGESIZE` | `mm_psize` 非 2 的幂或 <256 | 活动元页号 | psize 字段绝对偏移 |
| `META_PAGESIZE_UNSAFE` | 2 的幂但 >65536 | 活动元页号 | psize 字段 |
| `META_PAGE_UNREADABLE` | 元页 1 地址越界/截断 | 1 | 计算出的元页基址 |
| `META_PAGESIZE_MISMATCH` | 两个元页 psize 不一致 | 非活动元页号 | 其 psize 字段 |
| `META_ROOT_INVALID` | 根页号 <2（0/1 为元页） | 根页号 | 根字段偏移 |
| `META_DEPTH_BOMB` | 元数据/子库 `md_depth` > `max_tree_depth`（默认 64） | 元页或子根页 | depth 字段偏移 |
| `META_LAYOUT_UNKNOWN` | 两个元页均无有效魔数 | 0 | 0 |
| `PGNO_OFFSET_WRAP` | `pgno * mm_psize` 在 u64 中回绕（checked mul） | 涉事页号 | 回绕后的乘积 |
| `PAGE_OUT_OF_BOUNDS` | `[base, base+psize)` 超出文件 | 涉事页号 | 计算出的页基址 |
| `PAGE_PGNO_MISMATCH` | 页头 `mp_pgno` 与引用页号不符 | 引用页号 | 页基址+0 |
| `PAGE_BAD_TYPE` | 页标志不含任何已知树/溢出类型位 | 页号 | 页基址+10 |
| `PAGE_GEOMETRY_INVALID` | `mp_upper` 越界或 `mp_lower>mp_upper` | 页号 | 对应字段偏移 |
| `SLOT_TABLE_OUT_OF_BOUNDS` | 槽表区间 `[16,mp_lower)` 越界 | 页号 | `mp_lower` 字段或槽位 |
| `SLOT_OFFSET_OUT_OF_RANGE` | 槽值节点偏移不在 `[16,psize)` 或页头容不下节点头 | 页号 | 槽条目绝对偏移（`base+16+2i`） |
| `NODE_HEADER_OUT_OF_BOUNDS` | 8 字节节点头不可读 | 页号 | 节点起始 |
| `NODE_BODY_OUT_OF_BOUNDS` | 节点头+键+数据超出页 | 页号 | 节点数据起点 |
| `NODE_OVERLAP` | 节点区间互相重叠或侵入槽表/页头 | 页号 | 后一个（重叠）节点起始绝对偏移 |
| `CYCLE_BRANCH` | 分支子页边回到本根遍历已见页 | 重复页号 | 闭合边的子页号字段偏移 |
| `CYCLE_SUBDB` | 子库树内出现环路 | 重复页号 | 闭合边字段偏移 |
| `CYCLE_OVERFLOW` | 溢出链出现环路 | 重复页号 | 闭合链链接字偏移（`页基址+12`） |
| `DB_ALIAS_FREE_MAIN` | `FREE_DBI` 与 `MAIN_DBI` 根页相同 | 共享根页号 | 活动元页 `MAIN_ROOT` 字段偏移 |
| `PAGE_ALIAS_CONFLICT` | 同一物理页被不同树（FREE/MAIN/子库）引用 | 冲突页号 | 引用边字段偏移 |
| `OVERFLOW_BAD_TYPE` | `F_BIGDATA` 目标页无 `P_OVERFLOW` 且非存活页 | 目标页号 | 目标页 flags 或引用字段 |
| `OVERFLOW_COVERS_LIVE` | 溢出页/链链接落到元页或存活树页 | 被覆盖的存活页号 | 溢出链接字/引用字段偏移 |
| `TREE_DEPTH_EXCEEDED` | 实际下降深度超过 `max_tree_depth` | 触发超限的子页号 | 对应边字段偏移 |
| `TRAVERSAL_BUDGET_EXCEEDED` | 访问页数超过 `max_pages_visited`（默认 200 万） | 0 | 0 |
| `SUBDB_RECORD_INVALID` | `F_SUBDATA` 数据不足 32 字节或不可读 | 所在页号 | 节点数据起点 |
| `INTERNAL_ERROR` | 审计器内部异常兜底（不应出现） | 0 | 0 |

## 4. 资源与炸弹防护

- 所有读取经 `Image` 边界检查；页基址用 `checked_mul_u64/checked_add_u64`，
  回绕即报 `PGNO_OFFSET_WRAP`，绝不以回绕偏移索引。
- 槽数由 u16 `mp_lower` 导出，单页最多约 3.2 万槽；节点长度用 u64 计算后与
  `psize` 比较，不按攻击者给出的 `rsize` 分配或拷贝。
- 每个根遍历维护 `seen` 集合与深度计数；全局 `audited_pages`/`live_pages`/
  `overflow_pages`/`owner` 集合去重并检测别名；`max_pages_visited` 兜底。
- 默认深度上限 64（真实 LMDB 树深通常为个位数），可通过 `AuditOptions` 或
  CLI `--max-depth` 调整；长链样本在放宽到 200 后可放行，证明检测是阈值驱动。

## 5. 样本语料

`samples/benign/` 为合规镜像（必须 `PASS`），`samples/malicious/` 为 13 个
针对性畸形镜像（必须 `FAIL` 且命中对应码/页/偏移）。清单与断言见
`tests/test_lmdb_audit.cpp` 的 `kMaliciousCases`；样本由
`tools/sample_factory.h` 统一构造，`lmdb-make-samples` 可重新生成且字节可复现。

| 样本 | 命中码 | 页 | 关键偏移 |
|---|---|---:|---:|
| `benign/clean_kv_4k.mdb` | —（PASS，含子库+溢出链） | — | — |
| `benign/clean_kv_8k_branch.mdb` | —（PASS，分支扇出，8KiB 页） | — | — |
| `malicious/bad_magic.mdb` | `META_BAD_MAGIC` | 0 | 0 |
| `malicious/bad_pagesize.mdb` | `META_BAD_PAGESIZE` | 0 | 24 |
| `malicious/pgno_wrap.mdb` | `PGNO_OFFSET_WRAP` | 16 | 0（乘积回绕） |
| `malicious/page_oob.mdb` | `PAGE_OUT_OF_BOUNDS` | 999 | 4091904 |
| `malicious/slot_out_of_range.mdb` | `SLOT_OFFSET_OUT_OF_RANGE` | 2 | 8208 |
| `malicious/node_overlap.mdb` | `NODE_OVERLAP` | 2 | 12278 |
| `malicious/branch_cycle.mdb` | `CYCLE_BRANCH` | 2 | 12270 |
| `malicious/subdb_cycle.mdb` | `CYCLE_SUBDB` | 4 | 20471 |
| `malicious/overflow_cycle.mdb` | `CYCLE_OVERFLOW` | 5 | 24588 |
| `malicious/db_alias.mdb` | `DB_ALIAS_FREE_MAIN` | 2 | 4168 |
| `malicious/overflow_covers_live.mdb` | `OVERFLOW_COVERS_LIVE` | 2 | 20492 |
| `malicious/depth_chain.mdb` | `TREE_DEPTH_EXCEEDED` | 66 | 链边字段 |
| `malicious/depth_bomb_meta.mdb` | `META_DEPTH_BOMB` | 1 | 4160 |
