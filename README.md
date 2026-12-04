# MVCC Undo Chain & Purge Library (C++17)

一个零第三方依赖、可嵌入存储引擎的多版本并发控制库，按 MySQL InnoDB 的核心架构实现：
每行带隐藏列 `DB_TRX_ID` / `DB_ROLL_PTR`，旧版本通过 Undo Log 链逐跳重构；
后台 Purge 依据全局最老活跃 `ReadView` 水位回收 History List、物理删除
Delete-Mark 记录并清理二级索引旧条目、回收无引用 Undo 页。

严格编译选项：`-std=c++17 -Wall -Wextra -Wconversion -Werror`（测试与库均零告警）。

## 目录结构

- `include/mvcc/types.hpp` — `TrxId/TrxNo/RollPtr`、`Field/Row/Schema/IndexSpec`、RollPtr 编解码。
- `include/mvcc/read_view.hpp` — `ReadView`（`m_ids`、`up_limit_id`、`low_limit_id`、`low_limit_no`、`creator_trx_id`）与 InnoDB 式可见性裁决。
- `include/mvcc/undo.hpp` / `src/mvcc_engine.cpp` — `UndoRecord`（Insert/Update/DeleteMark 增量）、`UndoPage`、`UndoSpace`（页分配、槽位释放、空页回收、指针改写）。
- `include/mvcc/table.hpp` — 聚簇主键头版本 `Version` 与带版本标记的 `SecondaryIndex`。
- `include/mvcc/engine.hpp` / `src/mvcc_engine.cpp` — `Engine`、`Transaction`（含 savepoint 嵌套回滚）、`HistoryList`、`PurgeWatermark/PurgeResult`、链重构解析、Purge 安全清理、完整性校验。
- `tests/mvcc_test.cpp` — 10 个测试用例 / 475 项断言，覆盖任务要求的全部场景。
- `examples/demo.cpp` — 端到端可运行示例。
- `PurgeDaemon`（`include/mvcc/engine.hpp`）— 可选的后台 Purge 线程封装，周期调用 `Engine::purge()`，RAII 启停。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
./build/mvcc_demo
```

也可直接用 g++ 验证严格告警：

```bash
g++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude \
    tests/mvcc_test.cpp src/mvcc_engine.cpp -pthread -o mvcc_tests
./mvcc_tests
```

## 核心语义

**ReadView 可见性**（`ReadView::visible(trx_id)`）：
1. `trx_id == creator_trx_id` → 可见（事务自身写）；
2. `trx_id < up_limit_id`（最老活跃事务 id）→ 已提交，可见；
3. `trx_id >= low_limit_id`（视图创建后才分配的 id）→ 不可见；
4. 落在 `[up_limit_id, low_limit_id)` 时，`trx_id` 不在排序后的 `m_ids` 中才可见。

不可见时沿 `DB_ROLL_PTR` 取 `UndoRecord`：Update 用 `changes` 旧值逐列回滚增量，
DeleteMark 清除删除标记，Insert 真实出生点以 `kInsertBirthRollPtr` 哨兵终结链；
每跳重构出的 `Version` 再次过可见性裁决，直到找到视图可见版本。

**Undo 生命周期**：
- 纯 Insert Undo（无前置版本）在事务提交时立即释放，头版本 roll_ptr 改写为出生哨兵；
  同一事务后续 Update 的 `before_meta.roll_ptr` 同步改写。
- Update / DeleteMark Undo，以及“覆盖未 Purge 的 Delete-Mark 键”的桥接 Insert，
  在提交时以 `trx_no` 挂入全局有序 `HistoryList`（`std::map<TrxNo, HistoryNode>`）。

**Purge 安全水位**：
- `Engine::watermark()` 遍历注册的活跃 `ReadView`（`weak_ptr` 注册表），
  取最老视图（最小 `created_seq` / 最小 `low_limit_no`）的 `low_limit_no` 与 `up_limit_id`；
  无活跃视图时水位为 `UINT64_MAX`，可全量回收。
- `purge()` 在引擎互斥锁内按 `trx_no` 递增弹出所有 `trx_no < low_limit_no` 的节点。
- DeleteMark 记录处理前检查主键当前头版本：若 `head.trx_id == undo.trx_id && delete_mark`，
  说明未被后续事务覆盖 → 物理删除聚簇记录并清理该主键全部二级索引条目；
  否则（同主键被后续事务重插/覆盖，`DB_TRX_ID` 不同）触发防误删保护，
  仅清理本 DeleteMark 产生的旧二级索引标记条目。
- 记录释放后空 Undo 页立即回收（页 id 不复用，悬空指针可干净检测）；
  Purge 批次结束后把仍指向已释放记录的头指针改写为链终哨兵。

**并发模型**：引擎用一把 `std::mutex` 串行化元数据/链变更，读路径在锁内完成快照遍历；
行级锁（`row_locks_` + `condition_variable`，固定按主键升序加锁）支持
`lockRead()`（SELECT ... FOR UPDATE）与多写者并发；`ReadView` 为不可变快照值，
可被任意线程持有与传递。

## 测试覆盖

- `readview_visibility_matrix` — 可见性矩阵与视图水位字段捕获。
- `undo_chain_reconstruction_and_purge` — Update/DeleteMark 多跳重构（断言 hops 与历史值）、Purge 物理删除与二级索引清理。
- `long_transaction_blocks_purge_history_kept_alive` — 长事务持有 ReadView 期间 Purge 弹出 0 节点、6 条 Update Undo 与多页链保活，旧视图精确读出种子值；关闭后全量回收。
- `delete_then_reinsert_same_pk_guard` — 删除后同主键重插：旧视图经桥接链读到旧值；Purge 命中 `reinsert_guard_skips`，新行与新索引存活、旧索引条目清理；含第二轮循环。
- `delete_without_reinsert_physically_removed` — 无重插时物理删除与索引回收。
- `nested_savepoint_rollback_releases_undo_segments` — 两级嵌套 savepoint 回滚、索引条目还原、跨页 Undo 段释放与页计数。
- `full_rollback_reclaims_multipage_undo` — 多页 Update 链整体回滚、删除回滚恢复。
- `oldest_view_watermark_advances` — 多视图下最老水位主导 Purge，关闭后水位推进。
- `concurrent_snapshot_read_write_consistency` — 4 写者转账 + 4 读者快照校验
  （转账守恒 `Σbalance == 8000`、同一快照重复读稳定）+ 长生命周期快照全程不变 +
  Purge 线程并发回收，1200 次快照、0 违例；结束后 `integrityCheck()` 无错误。
- `background_purge_daemon_thread` — 启动 `PurgeDaemon` 后台线程，在 120 次插入/删除
  与 40 轮同主键删除重插期间持续 Purge，停止后完整性校验通过且最后重插行存活。

`Engine::integrityCheck()` 校验头 roll_ptr 无悬空、History 节点记录存在、
二级索引三套映射（records/by_key/by_pk）一致且无孤儿条目，可在任意阶段调用。
