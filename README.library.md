# jbd2audit — 离线 JBD2 日志完整性与事务安全审计库

`libjbd2audit.a` 是一个零第三方依赖的 C++17 静态库，用于在挂载允许自动日志回放
（Journal Replay）的不可信 ext4 镜像前，对其内嵌的 JBD2 大端二进制日志区做
离线取证审计。所有 CRC32C（Castagnoli 多项式 `0x1EDC6F41`，反射形式
`0x82F63B78`）均由库自身实现。

## 构建

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

库与测试统一使用 `-std=c++17 -Wall -Wextra -Wconversion -Wsign-conversion
-Werror -pedantic`，保证零告警编译。

> 若本机 `ar` 是依赖 `xcode-select` 的 shim，可显式指定真实归档器，例如：
> `cmake -S . -B build
> -DCMAKE_AR=/Library/Developer/CommandLineTools/usr/bin/ar
> -DCMAKE_RANLIB=/Library/Developer/CommandLineTools/usr/bin/ranlib`。

## 公共接口

仅暴露 `include/jbd2audit/jbd2audit.hpp`：

- `AuditJournal(image, config)`：输入连续的日志镜像字节与主文件系统几何/策略，
  返回 `AuditReport`。失败时 `report.status` 给出精确的攻击/非法类别，
  `report.error` 附带人类可读诊断、出错日志块号与事务序号。
- `Crc32C(...)`：可复用的 JBD2 风格 CRC32C（初值 `~0`，**无最终异或**，
  运行值可直接链接）。
- `AuditConfig`：`fs_block_count`（主 FS 总块数）、`journal_start_block` /
  `journal_blocks`（日志在主 FS 中的位置，用于自引用环路检测）、
  `extra_protected_blocks`（Block 0 之外的额外受保护块）、
  `reject_uncommitted`（截断事务是否硬失败）。
- `AuditReport`：超级块几何、全部已解析事务、按 JBD2 撤销语义得到的
  `effective_replay` 最终回放映射、被撤销目标与未提交事务列表。

## 审计覆盖

1. **超级块（Block 0）**：12 字节通用头（魔数 `0xC03B3998`、
   `h_blocktype == 4`、`h_sequence == 0`）；`s_blocksize` 为
   `[1024,65536]` 内的 2 的幂；`s_maxlen` 不超出镜像；`s_first >= 1`、
   `s_start ∈ [s_first, s_maxlen)`、`s_sequence != 0`；特性位
   （`64BIT 0x02` / `CSUM_V3 0x10`）。启用 `CSUM_V3` 时把 `s_checksum`
   （偏移 `0x1A2`）清零后对完整 `s_blocksize` 字节重算 CRC32C 比对，
   并拒绝 `s_checksum_type != 3` 的降级与缺失 `64BIT` 的非法组合。
2. **环形事务解析**：自 `s_start` 沿 `[s_first, s_maxlen)` 环绕，逐块校验
   魔数与精确递增（含 32 位回绕）的 `h_sequence`，任何序号跳跃/旧事务重放都被
   拦截；访问块集合防止重复块与环路。
   - **Descriptor（Type 1）**：支持 16 字节 `journal_block_tag3_t` 与多描述符
     块链、`ESCAPE`/`SAME_UUID`/`DELETED`/`LAST_TAG` 标志、外 UUID 比对、
     以 `s_uuid` 为种子的块尾 CRC，以及逐数据块的 tag 链式 CRC32C。
     目标块号越界、覆写 Block 0/受保护块、落入日志自身区域均被拒绝。
   - **Revoke（Type 5）**：`r_count` 满足 `16 <= r_count <= blocksize-4`
     且 8 字节对齐，校验块尾 CRC，全部 64 位撤销块号做越界检查，支持多块链。
   - **Commit（Type 2）**：序号与描述符一致，校验事务 CRC、块尾 CRC 与提交时间
     （`seconds != 0` 且 `nanoseconds < 10^9`）；缺失 Commit 记为未提交截断事务。
3. **撤销语义与冲突审计**：撤销记录 `R` 取消序号 `>= R` 的同块写；最终
   `effective_replay` 仅保留已提交、未被撤销且每个目标块序号最高的写。

## 测试

`tests/` 内的 `JournalBuilder` 可构造合法多事务环形日志（含环绕、描述符链、
ESCAPE、DELETED、外 UUID、多块 Revoke）并定点篡改任意字段。`jbd2audit_tests`
覆盖合法 `CSUM_V3` 全量校验、超级块/Descriptor/Data/Commit 各类 CRC 篡改、
目标越界与 Block 0 覆写、日志自引用、`r_count` 越界、未知 tag 标志、
序列号跳跃与 32 位回绕、撤销生效语义及截断事务等攻防场景。
