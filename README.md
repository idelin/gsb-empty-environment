# JBD2 风格环形物理日志与恢复库

这是一个可嵌入的 C++17、零第三方依赖的物理块日志库。它实现了 JBD2 的核心安全规则：

- 已提交事务按顺序写入固定大小的环形日志设备；
- 元数据块前 4 字节恰好等于 `0xC03B3998` 时自动转义，重放时恢复；
- 恢复严格分为 `SCAN`、`REVOKE`、`REPLAY` 三阶段；
- `REVOKE` 记录阻止旧事务覆盖已释放并重新分配给非日志数据的物理块；
- 支持环形回绕、Checkpoint 推进 `s_start`、CRC32C 校验及幂等重放。

日志设备和主数据设备通过 `jbd2::BlockDevice` 抽象接入，库本身不进行文件或系统 I/O。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
```

库和测试均以 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 构建。

## 快速使用

```cpp
#include "jbd2/journal.hpp"

using namespace jbd2;

MemoryBlockDevice journal_device(64, 4096);  // 64 个日志块
MemoryBlockDevice data_device(4096, 4096);   // 主数据设备

Journal::format(journal_device);

Journal journal(journal_device, data_device);

std::vector<std::uint8_t> metadata(4096, 0);
// ... 填充 metadata ...

Transaction txn;
txn.blocks.push_back(LogBlock{42, metadata});  // 物理块 42
txn.revokes.push_back(7);                       // 撤销更早事务对块 7 的写
const TransactionId tid = journal.commit(txn);
```

崩溃后：

```cpp
Recovery recovery(journal_device, data_device);
const RecoveryReport report = recovery.recover();
if (!report.ok) {
  // report.stop_reason 描述失败原因
}
```

`recover()` 在正常日志上可以重复调用，主数据设备结果不变。

## 公开 API

- `jbd2::BlockDevice`：固定块大小的读写接口，`read_block`/`write_block`/`flush`。
- `jbd2::MemoryBlockDevice`：内存设备，支持快照、恢复和原地破坏，便于测试。
- `jbd2::Journal`：格式化、提交事务、Checkpoint。
  - `commit(blocks, revokes)`：提交一个事务并返回事务序号。
  - `checkpoint()`：把所有已提交事务写入主设备并清空日志。
  - `checkpoint_through(tid)`：只 Checkpoint 不晚于 `tid` 的事务。
  - `start_block()`/`head_block()`/`next_transaction_id()`：诊断与测试接口。
- `jbd2::Recovery`：三阶段恢复；`scan_only()` 只校验和解析，不写主设备。
- `RecoveryReport`：`last_commit`、`truncated`、跳过的 Revoke 块数、每个事务的元数据等。

`JournalConfig::block_size == 0` 表示使用日志设备报告的块大小；日志设备与数据设备的块大小必须一致。

## 日志布局

所有多字节整数按小端序序列化。日志块 0 是超级块，环形区从 `s_first` 到 `s_maxlen - 1`。

超级块（块 0）：

| 偏移 | 字段 |
| ---: | --- |
| 0 | 魔数 `0xC03B3998` |
| 4 | 块类型 `4` |
| 8 | `s_sequence` |
| 12 | `s_start`（0 表示日志为空） |
| 16 | `s_maxlen` |
| 20 | `s_first` |
| 24 | `s_blocksize` |
| 28 | 超级块 CRC32C |

普通日志块头 16 字节：

| 偏移 | 字段 |
| ---: | --- |
| 0 | 魔数 `0xC03B3998` |
| 4 | 类型：`DESCRIPTOR=1`、`COMMIT=2`、`REVOKE=5` |
| 8 | 事务序号 |
| 12 | 整块 CRC32C（计算时该字段视为 0） |

一个事务的布局为：

```text
[REVOKE...] [DESCRIPTOR DATA...] [DESCRIPTOR DATA...] ... COMMIT
```

- `DESCRIPTOR` 的标签为 16 字节：8 字节目标物理块号、4 字节数据块 CRC32C、4 字节标志。
- 标志使用 JBD2 数值：`JBD2_FLAG_ESCAPE = 0x1`，`JBD2_FLAG_LAST_TAG = 0x8`。
- 若数据块前 4 字节等于日志魔数，写入端置 `ESCAPE`，日志内副本前 4 字节清零；重放/Checkpoint 时恢复魔数。
- 每个 `DESCRIPTOR` 块的最后一个标签带 `LAST_TAG`。
- `REVOKE` 块头后依次是计数、保留字段和若干 8 字节物理块号。
- `COMMIT` 保存整事务 CRC32C（覆盖 Revoke、Descriptor、Data 块）和事务日志块数量。

## 恢复规则

1. `SCAN`：从 `s_start` 开始按环形顺序解析连续事务序号。魔数不符、序号断层、任一 CRC 错误、缺少 `COMMIT`、或事务不完整时停止，`last_commit` 保留最后一个完整提交事务。
2. `REVOKE`：对不晚于 `last_commit` 的事务收集 `max_revoke_tid[block_nr]`。
3. `REPLAY`：按事务顺序重放数据块。只要 `tid <= max_revoke_tid[block_nr]` 就跳过该块；否则校验数据 CRC、恢复转义魔数并写入主设备。

这保证了以下关键场景：`T1` 把块 `B` 作为目录元数据写入日志，`T2` 撤销 `B`，随后普通文件直接写 `B`；崩溃后 `T1` 的旧目录内容不会覆盖新文件数据。若 `T3 > T2` 重新分配并写入 `B`，`T3` 仍会正常重放。

恢复过程不修改日志，因此连续调用两次恢复得到完全相同的主设备状态。

## 测试覆盖

`tests/test_journal.cpp` 包含以下场景：

- CRC32C 标准向量与增量计算；
- 魔数转义、日志副本清零、重放还原与双次恢复幂等；
- `T1` 写元数据 + `T2` Revoke 保护后来的非日志数据；
- `T3 > max_revoke_tid` 重新分配同一块后正常重放；
- 多 Descriptor、多 Revoke 块的大事务；
- 环形回绕、Checkpoint 推进 `s_start`、自动回收日志空间；
- 回绕后的未提交尾事务截断；
- 数据 CRC 损坏、序号断层、魔数损坏、缺少 `COMMIT` 的阻断；
- 断电后在损坏事务起点继续写入的恢复路径。
