# MVCC XID Wraparound Freeze Library

零依赖 C++17 关系型存储引擎库，提供可导入的元组 MVCC 可见性判定、
32 位 XID 回绕保护、嵌套 Savepoint/子事务语义、HOT 更新链追踪和 Vacuum
冻结回收。构建目标强制使用 `-std=c++17 -Wall -Wextra -Wconversion -Werror`。

## 构建与测试

```bash
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/mvcc_example
```

CMake 目标包括 `mvcc::mvcc` 静态库、`mvcc_tests` 回归测试和
`mvcc_example` 示例。公开头文件位于 `include/mvcc/`，伞头为
`include/mvcc/mvcc.hpp`；无第三方依赖。

## 语义要点

- XID 是 `uint32_t`：`InvalidXid=0`、`BootstrapXid=1`、`FrozenXid=2`，
  正常 XID 从 `3` 分配，`UINT32_MAX` 后回到 `3`。
- `xid_precedes(a,b)` 按 32 位模差符号位定义严格模环前后序；
  `xid_forward_distance(from,to)` 返回 `(to-from) mod 2^32`。
- `XidAllocator` 跟踪 `relfrozenxid`；未冻结年龄达到 `2^31-1` 时拒绝分配，
  Vacuum 推进水位后恢复。
- `TupleHeader` 保存 `xmin`、`xmax`、插入命令号 `cid`、删除命令号
  `xmax_cid` 和提交/回滚/冻结/HOT 提示位。
- `Snapshot` 保存 `xmin`、排他 cutoff `xmax` 和 `active_xids[]`；子事务通过
  resolver 映射到顶层事务。
- `HeapTupleSatisfiesMVCC` 处理提交/回滚提示、快照活跃集合、cutoff、
  同事务 cid 先后、自写自删、Savepoint 局部中止和已提交更新链。
- `TupleStore` 使用稳定版本 ID、行链向量和 `std::weak_ptr` 后继指针，
  链遍历带环检测与断链检测；HOT 链接通过提示位和 `hot_link` 标记。
- `MVCCEngine::vacuum` 综合当前快照、`SnapshotLease` 长期快照和活跃事务
  上下文确定最老水位，回收所有读者均不可见的版本，将安全旧 `xmin` 冻结为
  `FrozenXid`，修复更新链并推进 `relfrozenxid`。

## 验证

`tests/mvcc_tests.cpp` 包含 11 组测试、134 项断言，覆盖：

- `UINT32_MAX -> 3` 跨边界分配、模序和快照 cutoff。
- `2^31-1` 红线拒绝 `begin()`，Vacuum 推进后恢复。
- 同事务 cid 自写自删与纯 MVCC 分支。
- 三层嵌套 Savepoint 回滚及回滚后写入。
- Savepoint 内 HOT 更新回滚。
- 三版本 HOT/非 HOT 链与三个历史快照精确读数。
- 长期快照保护旧版本，释放后二次 Vacuum 回收冻结。
- 8 线程并发快照扫描与 24 写事务/4 读线程并发验证。
- 更新链环和断裂指针检测。

测试已通过 GCC 15 严格构建、CTest、AddressSanitizer+UndefinedBehaviorSanitizer
和 ThreadSanitizer 运行。

## 代码导航

- `include/mvcc/xid.hpp` 与 `src/xid.cpp`：XID 模运算和分配守卫。
- `include/mvcc/snapshot.hpp`：快照结构。
- `include/mvcc/tuple.hpp`：元组头和提示位。
- `include/mvcc/transaction.hpp` 与 `src/transaction.cpp`：事务状态目录。
- `include/mvcc/visibility.hpp` 与 `src/visibility.cpp`：MVCC 判定。
- `include/mvcc/table.hpp` 与 `src/table.cpp`：元组存储和更新链。
- `include/mvcc/vacuum.hpp` 与 `src/vacuum.cpp`：Vacuum 冻结回收。
- `include/mvcc/engine.hpp` 与 `src/engine.cpp`：线程安全门面。
- `examples/basic_usage.cpp`：端到端示例。
