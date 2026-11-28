宿主机磁盘取证与文件系统安全准入模块在挂载允许自动日志回放（Journal Replay）的不可信 Linux ext4 镜像前，需要对其内嵌的 JBD2（Journal Block Device 2）大端二进制日志区进行离线完整性与事务安全性审计，防止恶意镜像通过伪造 JBD2 超级块或提交块 CRC32C、在描述符块（Descriptor Block）中注入指向主文件系统超级块/越界块的恶意目标块号、构造事务序列号回绕/跳跃重放旧事务、或篡改撤销块（Revoke Block）触发内核回放时覆写敏感元数据。请在当前仓库中实现一个可嵌入的 C++17 静态库（仅提供头文件与库接口，零第三方依赖，自行实现 Castagnoli CRC32C，`-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译）：

1. **JBD2 大端日志超级块（Block 0）与 CRC32C 严格解析**：校验 12 字节通用头（大端魔数 `0xC03B3998`、`h_blocktype == 4 (JBD2_SUPERBLOCK_V2)`、`h_sequence == 0`）、`s_blocksize`（1024–65536 的 2 的幂次）、`s_maxlen`（日志总块数不超出日志镜像大小）、`s_first >= 1`、`s_sequence`、`s_start`、`s_feature_incompat`（识别 `CSUM_V3 0x10` 与 `64BIT 0x02`）；当启用 `CSUM_V3` 时将 `s_checksum` 清零后重算完整 `s_blocksize` 字节的 CRC32C 并比对，拒绝任何篡改或非法几何参数。
2. **事务序列（Descriptor / Data / Revoke / Commit Block）环绕解析与双重校验**：自 `s_start` 起沿日志环形缓冲区（`[s_first, s_maxlen)` 环绕）顺序解析每笔事务（校验每块 `h_magic == 0xC03B3998` 且 `h_sequence` 精确等于当前预期递增值）：
   - **Descriptor Block（Type 1）**：解析紧随 12 字节头后的 `journal_block_tag3_t`（16 字节：`t_blocknr`/`t_blocknr_high` 64 位目标块号、`t_flags` 含 `ESCAPE`/`SAME_UUID`/`DELETED`/`LAST_TAG` 与 `t_checksum`）直至 `LAST_TAG` 置位，校验尾部 4 字节 `jbd2_journal_block_tail` 的块 CRC32C（以 `s_uuid` 为种子）；对每条 Tag 对应的数据块验证 `t_checksum` 与实际数据块 CRC32C 匹配，且拦截任何越出主文件系统总块数或试图覆写受保护超级块（Block 0）的恶意目标块号。
   - **Revoke Block（Type 5）**：校验 `r_count`（`16 <= r_count <= s_blocksize - 4`、8 字节对齐）、尾部 CRC32C 以及全部被撤销 64 位块号不越界。
   - **Commit Block（Type 2）**：验证 `h_sequence` 与描述符一致、尾部 CRC32C 及提交时间合法；若事务缺失 Commit Block 标记为未提交截断事务。
3. **撤销表（Revoke）生效语义与跨事务目标冲突审计**：按 JBD2 回放语义构建最终将被写入主文件系统的有效目标块映射（被后续 Revoke Block 撤销的旧事务目标块不得回放），拦截重复日志块自引用环路、越界目标块与非法 `CSUM_V3` 降级。

交付头文件、源码、构建配置与单元测试，覆盖合法多事务环形 JBD2 日志与 `CSUM_V3` 全量校验、超级块/Descriptor/Data/Commit CRC32C 篡改、目标块号越界与覆写 Block 0 拦截、Revoke 块 `r_count` 越界以及事务序列号跳跃重放等攻防场景。
