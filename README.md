# MVCC XID / MultiXact / VACUUM Engine

零外部依赖的 C++17 多版本堆表核心库，提供 PostgreSQL 风格的 32 位 XID
回绕比较、CLOG 事务状态、快照可见性、MultiXact 共享行锁、VACUUM /
VACUUM FREEZE、Visibility Map 和 Anti-Wraparound 写事务硬阻断。

## 构建与测试

库和测试都使用严格告警编译：

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

核心编译参数为 `-std=c++17 -Wall -Wextra -Wconversion -Werror`。产物是静态库
`libmvcc.a`，CMake 目标为 `mvcc`（别名 `pgmvcc`）。

安装后可直接通过 CMake package 使用：

```cmake
find_package(mvcc CONFIG REQUIRED)
target_link_libraries(your_target PRIVATE mvcc::mvcc)
```

## 快速使用

```cpp
#include "mvcc/mvcc.hpp"

mvcc::MvccEngine engine;

const mvcc::Xid writer = engine.BeginWriteTransaction();
const mvcc::TupleId tuple = engine.Insert(writer, "payload");
engine.Commit(writer);

const mvcc::Snapshot snapshot = engine.GetSnapshot();
if (engine.IsVisible(mvcc::kInvalidXid, tuple, snapshot)) {
    // tuple is visible to this snapshot
}

// Freeze committed old tuples, advance relfrozenxid, and set ALL_VISIBLE |
// ALL_FROZEN for fully frozen pages.
engine.VacuumFreeze();
```

## 核心语义

### XID 与可见性

- 保留值：`0=Invalid`、`1=Bootstrap`、`2=Frozen`；普通事务号从 `3` 开始，
  `0xFFFFFFFF` 的下一个是 `3`。
- 普通 XID 的先后使用有符号 32 位模差，即模 `2^31` 半圆比较；保留值按数值序
  参与比较。恰好相距 `2^31` 的事务号不可可靠排序。
- 快照由 `xmin`、`xmax` 和活跃 XID 列表组成。Frozen/Bootstrap 永久可见；
  当前事务可见自己的行；早于 `xmin` 的 XID 再查 CLOG；位于 `xmax` 之后或
  活跃列表中的 XID 不可见。
- `Clog` 支持 InProgress、Committed、Aborted、SubCommitted、Frozen 状态查询。

### MultiXact

- 第一次 `FOR SHARE` / `FOR KEY SHARE` 占用行头单一 `xmax`。
- 第二个兼容锁会分配 `MultiXactId`，置位 `HEAP_XMAX_IS_MULTI`，成员保存为
  `(xid, lock_mode)`。
- `FOR UPDATE` 与所有现有活跃锁冲突时返回 `LockOutcome::Blocked`，不等待。
- `DELETE` / `UPDATE` 可在一个 MultiXact 中同时保存共享锁成员和唯一的
  `LockMode::Delete` 终结者；`ResolveXmax()` 将 `lockers` 与 `deleter` 分开。
  `FOR UPDATE` 的互斥阻塞语义不受此解析接口影响。
- `UPDATE` 会终结旧元组并插入新版本；旧元组上的锁成员会保留在 MultiXact 中。
- 兼容矩阵遵循行锁模式：KeyShare 仅与 Update 冲突；Share 与
  NoKeyUpdate/Update 冲突；NoKeyUpdate 与 Share/NoKeyUpdate/Update 冲突；
  Update 与所有模式冲突。

### VACUUM、Freeze 与 VM

- `Vacuum()` 使用 `OldestXmin` 与 `freeze_min_age` 计算冻结边界，清理已中止
  插入、已过最老快照的删除/更新版本，并逐成员清理 MultiXact。
- MultiXact 清理规则：已中止成员删除；已提交/已中止的非删除锁成员删除；
  进行中成员保留；已提交的删除者保留，直到所有成员完成且删除者早于
  `OldestXmin`。
- `VacuumFreeze()` 使用 `next_xid` 作为冻结边界，冻结所有已提交普通 `xmin`
  为 `Frozen`，并把 `relfrozenxid` 推进到无需再冻结的位置。
- 普通 `Vacuum` 跳过 `ALL_VISIBLE` 页；`VacuumFreeze` 跳过 `ALL_FROZEN` 页。
- `MarkAllFrozen` 同时置位 `ALL_VISIBLE | ALL_FROZEN`。
- `Insert`、`Update`、`Delete` 立即清除受影响页的 VM 标志。

### Anti-Wraparound

- 默认硬安全线为 `2^31 - 1`。当
  `age(relfrozenxid, next_xid) >= hard_limit - safety_margin` 时，
  `BeginWriteTransaction()` / `Begin(false)` 抛出 `AntiWraparoundError`。
- 只读事务仍可开始；推进 `relfrozenxid` 的唯一途径是 VACUUM/FREEZE。
- `EngineConfig::anti_wraparound` 可配置安全线和预留余量。
- `AdvanceNextXid(count)` 是测试/仿真钩子，用于快速跨过数十亿事务号或完整
  `2^32` 回绕，不会创建 CLOG 记录。

## 目录

- `include/mvcc/xid.hpp`：XID 常量、回绕比较、事务号推进。
- `include/mvcc/clog.hpp`：CLOG 状态查询。
- `include/mvcc/transaction.hpp`：事务管理、快照。
- `include/mvcc/multixact.hpp`：锁模式、冲突矩阵、MultiXact 映射。
- `include/mvcc/heap.hpp`：堆页、行头、锁/写路径、VACUUM、VM。
- `include/mvcc/engine.hpp`：引擎封装与防回绕策略。
- `tests/test_main.cpp`：回绕可见性、30 亿事务冻结、硬阻断、MultiXact 混合
  状态和 VM 写清除验收。
